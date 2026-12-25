// The OpenGL renderer's world from buffers.
//
// The game draws its walls and floors a polygon at a time: each cell in view
// set up, each of its polygons clipped to what the portals before it show,
// its texture coordinates worked out, its light map found in a cache of
// 64x64 pages, projected and handed over -- every frame, all on the CPU. In
// a big view (The Tarnished Mirror's harbour: some 4,000 polygons) that was
// 4 ms of a frame.
//
// Here a mission's polygons are put in a vertex buffer once, with their
// texture and light map coordinates, and their light maps in atlas pages; a
// frame draws the cells in view (the game still finds them) with a draw for
// each texture, the depth test sorting out what is in front -- the old way
// sorted them by the portals. A light map is made again only when its
// animated lights change, or a moving light lights it (as the cache did).
//
// Drawn the old way still: water and other rendered portals, the sky, lava,
// a moving texture (a cell's motion: flowing water), a texture with moving
// layers (its .mtl's), a polygon the game draws over (RENDER_CALLBACK).
// DARK_GL_WORLD_BUFFERS=0: all of it the old way.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include <lg.h>
#include <dev2d.h>
#include <r3d.h>
#include <mprintf.h>
#include <lgd3d.h>
#include <wrdb.h>
#include <wrdbrend.h>
#include <wrfunc.h>
#include <port.h>
#include <portdraw.h>
#include <render_backend.h>
#ifdef DARK_RT
#include <render_rt.h>
#endif

extern BOOL g_lgd3d;
extern BOOL g_zbuffer;
extern BOOL portal_multitexture;
extern void portsurf_update_bits(uchar *dst, int row, PortalLightMap *lt);
extern int ptdrawhw_world_uvs(PortalCell *r, int cell, PortalPolygonCore *poly, PortalPolygonRenderInfo *render,
                              PortalLightMap *lt, int voff, grs_bitmap *tex, float *uv, float *lm);
extern int ptdrawhw_world_special_texture(int id);
extern void *lgd3d_world_texture(grs_bitmap *bm, float *uvScale, int *passes);
extern int lgd3d_world_depth(float *z1, float *z2, float *xoff, float *yoff);
extern void lgd3d_get_opaque_texture_bitmask(grs_rgb_bitmask *m);

// (this frame's world is drawn from the buffers: draw_surface_* pass over the
// polygons in them)
int portal_glw_drawing = 0;

#define GLW_PAGE 2048
#define GLW_MAX_PAGES 16

typedef struct {
   int first, count;
   int tex;
   int page;
} glw_run;

typedef struct {
   short x, y;       // its place in its page (its border's corner)
   signed char page; // -1: no light map (white)
   uchar was_dynamic;
} glw_slot;

static int g_known_cells = -1;
static void *g_known_first = NULL, *g_known_pool = NULL;
static float g_known_at[3];
static int g_built = 0, g_failed = 0;
static int *g_cell_run_first = NULL;   // wr_num_cells + 1
static glw_run *g_runs = NULL;
static int *g_cell_slot_base = NULL;   // wr_num_cells
static glw_slot *g_slots = NULL;
static int g_pages = 0;
static int g_565 = 0;

int g_glw_off = 0;   // (a test script's, testdriver.cpp: "buffers:0")

static int glw_wanted(void)
{
   if (g_glw_off)
      return 0;
   static int s_env = -1;
   if (s_env < 0) {
      const char *e = getenv("DARK_GL_WORLD_BUFFERS");
      s_env = !(e && e[0] == '0');
   }
   if (!s_env || !g_lgd3d || !g_zbuffer || !portal_multitexture || g_failed)
      return 0;
#ifdef DARK_RT
   if (RenderRTActive())
      return 0;
#endif
   return 1;
}

// ---- the atlas (shelves, in pages) ------------------------------------------
static int g_shelf_y[GLW_MAX_PAGES], g_shelf_h[GLW_MAX_PAGES], g_shelf_x[GLW_MAX_PAGES];

static void atlas_reset(void)
{
   memset(g_shelf_y, 0, sizeof(g_shelf_y));
   memset(g_shelf_h, 0, sizeof(g_shelf_h));
   memset(g_shelf_x, 0, sizeof(g_shelf_x));
   g_pages = 1;
   // (page 0's corner: white, for polygons without a light map)
   g_shelf_x[0] = 4;
   g_shelf_h[0] = 4;
}

static int atlas_place(int w, int h, int *px, int *py)
{
   int p;
   for (p = 0; p < GLW_MAX_PAGES; ++p) {
      if (p >= g_pages)
         g_pages = p + 1;
      if (g_shelf_x[p] + w > GLW_PAGE) {
         // the next shelf
         g_shelf_y[p] += g_shelf_h[p];
         g_shelf_x[p] = 0;
         g_shelf_h[p] = 0;
      }
      if (g_shelf_y[p] + h > GLW_PAGE)
         continue;
      if (h > g_shelf_h[p])
         g_shelf_h[p] = h;
      *px = g_shelf_x[p];
      *py = g_shelf_y[p];
      g_shelf_x[p] += w;
      return p;
   }
   return -1;
}

// ---- light maps ----------------------------------------------------------------
static void decode16(ushort v, uchar *o)
{
   if (g_565) {
      o[0] = (uchar)(((v >> 11) & 31) * 255 / 31);
      o[1] = (uchar)(((v >> 5) & 63) * 255 / 63);
      o[2] = (uchar)((v & 31) * 255 / 31);
   } else {
      o[0] = (uchar)(((v >> 10) & 31) * 255 / 31);
      o[1] = (uchar)(((v >> 5) & 31) * 255 / 31);
      o[2] = (uchar)((v & 31) * 255 / 31);
   }
   o[3] = 255;
}

// its light map (as it is lit now) into its place, with a texel's border of
// its edges round it (no neighbour's light bled in by the filtering)
static void glw_put_lightmap(PortalCell *r, PortalLightMap *lt, const glw_slot *s)
{
   static ushort *s_bits = NULL;
   static uchar *s_rgba = NULL;
   static int s_size = 0;
   const int w = lt->w, h = lt->h, bw = w + 2, bh = h + 2;
   int x, y;
   ushort *was_list = cur_anim_light_index_list;
   if (w <= 0 || h <= 0 || s->page < 0)
      return;
   if (bw * bh > s_size) {
      free(s_bits);
      free(s_rgba);
      s_size = bw * bh;
      s_bits = (ushort *)malloc(sizeof(ushort) * s_size);
      s_rgba = (uchar *)malloc(4 * s_size);
      if (!s_bits || !s_rgba) {
         s_size = 0;
         return;
      }
   }
   cur_anim_light_index_list = r->anim_light_index_list;
   portsurf_update_bits((uchar *)s_bits, w * (int)sizeof(ushort), lt);
   cur_anim_light_index_list = was_list;
   for (y = 0; y < bh; ++y) {
      const int sy = y == 0 ? 0 : (y > h ? h - 1 : y - 1);
      for (x = 0; x < bw; ++x) {
         const int sx = x == 0 ? 0 : (x > w ? w - 1 : x - 1);
         decode16(s_bits[sy * w + sx], &s_rgba[(y * bw + x) * 4]);
      }
   }
   RenderBackendWorldPutLightmap(s->page, s->x, s->y, bw, bh, s_rgba);
}

// ---- building it ---------------------------------------------------------------
typedef struct {
   int tex, page, poly, voff;
} glw_item;

static int item_cmp(const void *a, const void *b)
{
   const glw_item *x = (const glw_item *)a, *y = (const glw_item *)b;
   if (x->tex != y->tex)
      return x->tex - y->tex;
   if (x->page != y->page)
      return x->page - y->page;
   return x->poly - y->poly;
}

static int glw_world_changed(void)
{
   PortalCell *first = wr_num_cells > 0 ? WR_CELL(0) : NULL;
   if (!first || !first->vpool)
      return 0;
   return !(g_known_cells == wr_num_cells && g_known_first == (void *)first && g_known_pool == (void *)first->vpool &&
            g_known_at[0] == first->vpool[0].x && g_known_at[1] == first->vpool[0].y &&
            g_known_at[2] == first->vpool[0].z);
}

static void glw_free(void)
{
   free(g_cell_run_first); g_cell_run_first = NULL;
   free(g_runs); g_runs = NULL;
   free(g_cell_slot_base); g_cell_slot_base = NULL;
   free(g_slots); g_slots = NULL;
   g_built = 0;
}

static int glw_build(void)
{
   PortalCell *first = WR_CELL(0);
   int c, total_slots = 0, total_tris = 0, nverts = 0, nruns = 0, polys = 0, old_way = 0, lms = 0;
   float *verts = NULL;
   glw_item *items = NULL;
   static char tex_passes[65536];   // 0 unknown, 1 none, 2 moving layers
   grs_rgb_bitmask mask;

   glw_free();
   g_known_cells = wr_num_cells;
   g_known_first = first;
   g_known_pool = first->vpool;
   g_known_at[0] = first->vpool[0].x; g_known_at[1] = first->vpool[0].y; g_known_at[2] = first->vpool[0].z;

   lgd3d_get_opaque_texture_bitmask(&mask);
   g_565 = mask.green == 0x07e0;
   memset(tex_passes, 0, sizeof(tex_passes));
   atlas_reset();

   g_cell_run_first = (int *)malloc(sizeof(int) * (wr_num_cells + 1));
   g_cell_slot_base = (int *)malloc(sizeof(int) * (wr_num_cells + 1));
   for (c = 0; c < wr_num_cells; ++c) {
      PortalCell *r = WR_CELL(c);
      int p, voff = 0;
      g_cell_slot_base[c] = total_slots;
      if (!r)
         continue;
      total_slots += r->num_render_polys;
      for (p = 0; p < r->num_render_polys; ++p) {
         r->poly_list[p].flags &= ~RENDER_GL_BUFFERED;
         if (r->poly_list[p].num_vertices >= 3)
            total_tris += r->poly_list[p].num_vertices - 2;
      }
      (void)voff;
   }
   g_cell_slot_base[wr_num_cells] = total_slots;
   g_slots = (glw_slot *)calloc(total_slots > 0 ? total_slots : 1, sizeof(glw_slot));
   verts = (float *)malloc(sizeof(float) * 7 * 3 * (total_tris > 0 ? total_tris : 1));
   g_runs = (glw_run *)malloc(sizeof(glw_run) * (total_slots > 0 ? total_slots : 1));
   items = (glw_item *)malloc(sizeof(glw_item) * 256);
   if (!g_cell_run_first || !g_cell_slot_base || !g_slots || !verts || !g_runs || !items) {
      free(verts); free(items);
      glw_free();
      return 0;
   }

   for (c = 0; c < wr_num_cells; ++c) {
      PortalCell *r = WR_CELL(c);
      int p, voff = 0, solid, nitems = 0, k;
      g_cell_run_first[c] = nruns;
      if (!r)
         continue;
      solid = r->num_polys - r->num_portal_polys;
      for (p = 0; p < r->num_render_polys; voff += r->poly_list[p].num_vertices, ++p) {
         PortalPolygonCore *poly = &r->poly_list[p];
         PortalPolygonRenderInfo *ri = &r->render_list[p];
         glw_slot *s = &g_slots[g_cell_slot_base[c] + p];
         const int tid = ri->texture_id;
         grs_bitmap *tex;
         s->page = -1;
         if (p >= solid || poly->motion_index || (poly->flags & RENDER_CALLBACK) || poly->num_vertices < 3 ||
             tid >= 65536 || ptdrawhw_world_special_texture(tid)) {
            ++old_way;
            continue;
         }
         tex = portal_get_texture(tid);
         if (!tex) {
            ++old_way;
            continue;
         }
         if (!tex_passes[tid]) {
            float sc[2];
            int passes = 0;
            lgd3d_world_texture(tex, sc, &passes);
            tex_passes[tid] = passes ? 2 : 1;
         }
         if (tex_passes[tid] == 2) {
            ++old_way;
            continue;
         }
         // its light map's place
         if (!(poly->flags & RENDER_DOESNT_LIGHT) && r->light_list && !r->num_full_bright &&
             r->light_list[p].w > 0 && r->light_list[p].h > 0) {
            int x, y;
            const int page = atlas_place(r->light_list[p].w + 2, r->light_list[p].h + 2, &x, &y);
            if (page >= 0) {
               s->page = (signed char)page;
               s->x = (short)x;
               s->y = (short)y;
               ++lms;
            }
         }
         items[nitems].tex = tid;
         items[nitems].page = s->page < 0 ? 0 : s->page;
         items[nitems].poly = p;
         items[nitems].voff = voff;
         ++nitems;
      }
      qsort(items, nitems, sizeof(glw_item), item_cmp);
      for (k = 0; k < nitems; ++k) {
         const int p = items[k].poly;
         PortalPolygonCore *poly = &r->poly_list[p];
         PortalPolygonRenderInfo *ri = &r->render_list[p];
         glw_slot *s = &g_slots[g_cell_slot_base[c] + p];
         PortalLightMap *lt = s->page >= 0 ? &r->light_list[p] : NULL;
         const int n = poly->num_vertices;
         const mxs_vector *nrm = &r->plane_list[poly->planeid].normal;
         float uv[2 * 256], lm[2 * 256];
         int i, start;
         if (!ptdrawhw_world_uvs(r, c, poly, ri, lt, items[k].voff, portal_get_texture(items[k].tex), uv, lm)) {
            s->page = -1;
            continue;
         }
         poly->flags |= RENDER_GL_BUFFERED;
         ++polys;
         start = nverts;
         for (i = 2; i < n; ++i) {
            int idx[3] = {0, i - 1, i}, j;
            const mxs_vector *a = &r->vpool[r->vertex_list[items[k].voff]];
            const mxs_vector *b = &r->vpool[r->vertex_list[items[k].voff + i - 1]];
            const mxs_vector *d = &r->vpool[r->vertex_list[items[k].voff + i]];
            mxs_vector e1, e2, cr;
            mx_sub_vec(&e1, b, a);
            mx_sub_vec(&e2, d, a);
            mx_cross_vec(&cr, &e1, &e2);
            // (wound counter-clockwise seen from its front: the side its
            // plane faces, the cell's inside)
            if (mx_dot_vec(&cr, nrm) < 0.0f) {
               idx[1] = i;
               idx[2] = i - 1;
            }
            for (j = 0; j < 3; ++j) {
               const int vi = idx[j];
               const mxs_vector *w = &r->vpool[r->vertex_list[items[k].voff + vi]];
               float *o = &verts[nverts * 7];
               o[0] = w->x; o[1] = w->y; o[2] = w->z;
               o[3] = uv[vi * 2]; o[4] = uv[vi * 2 + 1];
               if (lt) {
                  o[5] = (s->x + 0.5f + lm[vi * 2]) / (float)GLW_PAGE;
                  o[6] = (s->y + 0.5f + lm[vi * 2 + 1]) / (float)GLW_PAGE;
               } else {
                  o[5] = o[6] = 2.0f / (float)GLW_PAGE;
               }
               ++nverts;
            }
         }
         // its run: the last one's, if the same texture and page
         if (nruns > g_cell_run_first[c] && g_runs[nruns - 1].tex == items[k].tex &&
             g_runs[nruns - 1].page == items[k].page && g_runs[nruns - 1].first + g_runs[nruns - 1].count == start) {
            g_runs[nruns - 1].count += nverts - start;
         } else {
            g_runs[nruns].first = start;
            g_runs[nruns].count = nverts - start;
            g_runs[nruns].tex = items[k].tex;
            g_runs[nruns].page = items[k].page;
            ++nruns;
         }
      }
   }
   g_cell_run_first[wr_num_cells] = nruns;
   free(items);

   if (!RenderBackendWorldSetPages(g_pages, GLW_PAGE) || !RenderBackendWorldSetVertices(verts, nverts)) {
      free(verts);
      glw_free();
      g_failed = 1;
      fprintf(stderr, "OpenGL: the world from buffers could not be set up: drawn a polygon at a time\n");
      return 0;
   }
   free(verts);
   // the light maps, as lit now
   for (c = 0; c < wr_num_cells; ++c) {
      PortalCell *r = WR_CELL(c);
      int p;
      if (!r)
         continue;
      for (p = 0; p < r->num_render_polys; ++p) {
         glw_slot *s = &g_slots[g_cell_slot_base[c] + p];
         if (s->page >= 0 && (r->poly_list[p].flags & RENDER_GL_BUFFERED))
            glw_put_lightmap(r, &r->light_list[p], s);
      }
   }
   g_built = 1;
   fprintf(stderr, "OpenGL: the world from buffers: %d polygons (%d triangles) in %d runs, %d light maps in %d page(s) of %d; "
           "%d polygons the old way (water, sky, moving)\n",
           polys, nverts / 3, nruns, lms, g_pages, GLW_PAGE, old_way);
   return 1;
}

// ---- a frame ---------------------------------------------------------------------
static double glw_now(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
static double g_t_lm, g_t_runs, g_t_draw;
static int g_n_lm, g_n_frames, g_n_draws;

// the camera: world to view space (rows x, y, z: 4 each), from r3d's own
// transform of points
static void glw_camera(float cam[12])
{
   static mxs_vector src[4] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
   r3s_point pts[4];
   int i;
   r3_start_block();
   r3_set_clipmode(R3_CLIP);
   r3_transform_block(4, pts, src);
   r3_end_block();
   for (i = 0; i < 3; ++i) {
      const float o = (&pts[0].p.x)[i];
      cam[i * 4 + 0] = (&pts[1].p.x)[i] - o;
      cam[i * 4 + 1] = (&pts[2].p.x)[i] - o;
      cam[i * 4 + 2] = (&pts[3].p.x)[i] - o;
      cam[i * 4 + 3] = o;
   }
}

#define GLW_HASH 4096
typedef struct {
   int key, tex, page, count, at;
} glw_bucket;

static glw_bucket *g_sort_buckets;
static int bucket_cmp(const void *a, const void *b)
{
   const glw_bucket *x = &g_sort_buckets[*(const int *)a], *y = &g_sort_buckets[*(const int *)b];
   if (x->page != y->page)
      return x->page - y->page;
   return x->tex - y->tex;
}

void portal_glw_frame(const int *cells, int ncells)
{
   static glw_bucket buckets[GLW_HASH];
   static int used[GLW_HASH];
   static int *firsts = NULL, *counts = NULL;
   static int cap = 0;
   int nused = 0, i, total = 0;
   float cam[12], prj[6], z1, z2, xo, yo, det;

   portal_glw_drawing = 0;
   if (!glw_wanted() || wr_num_cells <= 0 || ncells <= 0)
      return;
   if (!lgd3d_world_depth(&z1, &z2, &xo, &yo) || r3d_glob.cur_space == R3_LINEAR_SPACE)
      return;
   if (!g_built || glw_world_changed()) {
      if (!glw_build())
         return;
   }

   double t0 = glw_now(), t1, t2;
   // the light maps that changed: their animated lights, a moving light's
   for (i = 0; i < ncells; ++i) {
      const int c = cells[i];
      PortalCell *r = WR_CELL(c);
      int p;
      uint changed;
      if (!r || !r->light_list || r->num_full_bright)
         continue;
      changed = r->changed_anim_light_bitmask;
      for (p = 0; p < r->num_render_polys; ++p) {
         glw_slot *s = &g_slots[g_cell_slot_base[c] + p];
         PortalLightMap *lt;
         if (s->page < 0 || !(r->poly_list[p].flags & RENDER_GL_BUFFERED))
            continue;
         lt = &r->light_list[p];
         if ((lt->anim_light_bitmask & changed) || lt->dynamic_light || s->was_dynamic) {
            glw_put_lightmap(r, lt, s);
            ++g_n_lm;
         }
         s->was_dynamic = lt->dynamic_light != NULL;
      }
   }

   t1 = glw_now();
   g_t_lm += t1 - t0;
   // the cells' runs, by texture and page
   for (i = 0; i < ncells; ++i) {
      const int c = cells[i];
      int k;
      for (k = g_cell_run_first[c]; k < g_cell_run_first[c + 1]; ++k) {
         const glw_run *run = &g_runs[k];
         const int key = run->tex * GLW_MAX_PAGES + run->page;
         unsigned h = ((unsigned)key * 2654435761u) >> 20;
         while (1) {
            glw_bucket *b = &buckets[h & (GLW_HASH - 1)];
            if (b->count == 0) {
               b->key = key;
               b->tex = run->tex;
               b->page = run->page;
               used[nused++] = (int)(h & (GLW_HASH - 1));
            }
            if (b->key == key) {
               ++b->count;
               break;
            }
            ++h;
         }
         ++total;
      }
   }
   if (total == 0) {
      return;
   }
   if (total > cap) {
      free(firsts);
      free(counts);
      cap = total * 2;
      firsts = (int *)malloc(sizeof(int) * cap);
      counts = (int *)malloc(sizeof(int) * cap);
      if (!firsts || !counts) {
         cap = 0;
         for (i = 0; i < nused; ++i)
            buckets[used[i]].count = 0;
         return;
      }
   }
   {
      int at = 0;
      for (i = 0; i < nused; ++i) {
         buckets[used[i]].at = at;
         at += buckets[used[i]].count;
         buckets[used[i]].count = 0;
      }
   }
   for (i = 0; i < ncells; ++i) {
      const int c = cells[i];
      int k;
      for (k = g_cell_run_first[c]; k < g_cell_run_first[c + 1]; ++k) {
         const glw_run *run = &g_runs[k];
         const int key = run->tex * GLW_MAX_PAGES + run->page;
         unsigned h = ((unsigned)key * 2654435761u) >> 20;
         glw_bucket *b;
         while ((b = &buckets[h & (GLW_HASH - 1)])->key != key)
            ++h;
         firsts[b->at + b->count] = run->first;
         counts[b->at + b->count] = run->count;
         ++b->count;
      }
   }

   t2 = glw_now();
   g_t_runs += t2 - t1;
   glw_camera(cam);
   // (sx = x * k / z + x_off, in 16.16: in the projection space x comes
   // scaled already, k 1; else k is x_prj)
   prj[0] = (r3d_glob.cur_space == R3_PROJECT_SPACE ? 1.0f : r3d_glob.x_prj) / 65536.0f;
   prj[1] = (r3d_glob.x_off + 0x8000) / 65536.0f + xo;
   prj[2] = (r3d_glob.cur_space == R3_PROJECT_SPACE ? 1.0f : r3d_glob.y_prj) / 65536.0f;
   prj[3] = (r3d_glob.y_off + 0x8000) / 65536.0f + yo;
   prj[4] = z1;
   prj[5] = z2;
   det = cam[0] * (cam[5] * cam[10] - cam[6] * cam[9]) - cam[1] * (cam[4] * cam[10] - cam[6] * cam[8]) +
         cam[2] * (cam[4] * cam[9] - cam[5] * cam[8]);
   // (DARK_GL_WORLD_LOG: a point of the world, by the game's projection and
   // by the buffers', once a few seconds)
   {
      static int s_log = -1, s_frame = 0;
      if (s_log < 0)
         s_log = getenv("DARK_GL_WORLD_LOG") != NULL;
      if (s_log && (s_frame++ % 300) == 0 && g_runs && g_runs[g_cell_run_first[cells[0]]].count > 0 &&
          g_cell_run_first[cells[0]] < g_cell_run_first[cells[0] + 1]) {
         PortalCell *r = WR_CELL(cells[0]);
         mxs_vector w = r->vpool[r->vertex_list[0]];
         r3s_point pt;
         float c[3];
         int j;
         r3_start_block();
         r3_set_clipmode(R3_NO_CLIP);
         r3_transform_block(1, &pt, &w);
         r3_end_block();
         for (j = 0; j < 3; ++j)
            c[j] = cam[j * 4] * w.x + cam[j * 4 + 1] * w.y + cam[j * 4 + 2] * w.z + cam[j * 4 + 3];
         fprintf(stderr, "GLW: point %.1f %.1f %.1f: game's camera %.2f %.2f %.2f screen %.2f %.2f; ours %.2f %.2f %.2f "
                         "screen %.2f %.2f depth %.4f (det %.2f, prj %.1f %.1f %.1f %.1f %.3f %.3f)\n",
                 w.x, w.y, w.z, pt.p.x, pt.p.y, pt.p.z, pt.grp.sx / 65536.0f, pt.grp.sy / 65536.0f, c[0], c[1], c[2],
                 prj[0] * c[0] / c[2] + prj[1], prj[2] * c[1] / c[2] + prj[3], z1 - z2 / c[2], det, prj[0], prj[1],
                 prj[2], prj[3], z1, z2);
      }
   }
   {
      static int s_flip = -1;
      if (s_flip < 0)
         s_flip = getenv("DARK_GL_WORLD_FLIP") != NULL;
      RenderBackendWorldBegin(cam, prj, (det > 0.0f) != (s_flip != 0));
   }
   // (by page, then texture: each page bound once)
   g_sort_buckets = buckets;
   qsort(used, nused, sizeof(int), bucket_cmp);
   for (i = 0; i < nused; ++i) {
      glw_bucket *b = &buckets[used[i]];
      grs_bitmap *tex = portal_get_texture(b->tex);
      if (tex && b->count > 0) {
         float sc[2];
         int passes = 0;
         if (lgd3d_world_texture(tex, sc, &passes))
            RenderBackendWorldDraw(b->page, sc[0], sc[1], &firsts[b->at], &counts[b->at], b->count);
      }
      b->count = 0;
   }
   RenderBackendWorldEnd();
   // (the sky, water and moving polygons come after the walls now, not in
   // their back to front order: only where nothing nearer is. Off, as a
   // screen flash or a first frame leaves it, they covered the walls.)
   lgd3d_set_zcompare(TRUE);
   portal_glw_drawing = 1;
   g_t_draw += glw_now() - t2;
   g_n_draws += nused;
   if (++g_n_frames >= 300) {
      static int s_log = -1;
      if (s_log < 0)
         s_log = getenv("DARK_GL_WORLD_LOG") != NULL;
      if (s_log)
         fprintf(stderr, "GLW: per frame: light maps made %.1f (%.2f ms), runs gathered %.2f ms, %.0f draws %.2f ms; "
                         "%d cells in view\n",
                 g_n_lm / (double)g_n_frames, g_t_lm * 1000.0 / g_n_frames, g_t_runs * 1000.0 / g_n_frames,
                 g_n_draws / (double)g_n_frames, g_t_draw * 1000.0 / g_n_frames, ncells);
      g_t_lm = g_t_runs = g_t_draw = 0.0;
      g_n_lm = g_n_frames = g_n_draws = 0;
   }
}
