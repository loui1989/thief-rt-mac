// drkitempic.cpp: an item's picture for the Remastered menus' shop (and
// anywhere else their pages show one): its model drawn here, in software,
// straight into RGBA -- its own textures (the true-colour ones where the
// Remastered's are loaded), lit from above the camera, edges smoothed.
//
// (The classic shop drew items through the engine's old software
// rasteriser into a 16-bit canvas; with hardware textures loaded, and the
// Remastered's true-colour ones, its colours came out as noise.)
#include <lg.h>
#include <g2.h>
#include <r3d.h>
#include <md.h>
#include <matrix.h>
#include <objmodel.h>
#include <mnumprop.h>
#include <palmgr.h>
#include <tmgr.h>
#include <restruecolor.h>
#include <appagg.h>
#include <resapi.h>
#include <imgrstyp.h>

#include <drkitempic.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

extern "C" texture_manager* r3d_tmgr;

namespace
{

struct Vec
{
   float x, y, z;
};

Vec sub(const Vec& a, const Vec& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec cross(const Vec& a, const Vec& b)
{
   return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
float dot(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec norm(const Vec& a)
{
   const float l = std::sqrt(dot(a, a));
   return l > 1e-9f ? Vec{ a.x / l, a.y / l, a.z / l } : Vec{ 0, 0, 1 };
}

// A texture's pixels as RGBA: its true-colour image if it has one, or its
// 16-bit or palettized bits (put back from the texture manager if loaded).
struct Texture
{
   int w = 0, h = 0;
   std::vector<uint32_t> px;
};

} // namespace

namespace
{
bool read_texture(grs_bitmap* bm, Texture& out, const uchar* palette = NULL);
}

// An image resource as RGBA, by its path ("fam/_ND/Kubtex/Wtudor6c_e": the
// folder, then the name without its extension), found as the game finds its
// textures -- the fan mission's, the mods', the game's; any of their image
// formats (a DDS, a PNG, a PCX). Malloc'd; 0 if there is none.
extern "C" int DarkImageResourceRGBA(const char* path, unsigned char** rgba, int* w, int* h)
{
   *rgba = NULL;
   *w = *h = 0;
   if (!path || !*path)
      return 0;
   char dir[260], name[260];
   const char* slash = strrchr(path, '/');
   if (!slash)
      slash = strrchr(path, '\\');
   if (slash)
   {
      snprintf(dir, sizeof(dir), "%.*s", int(slash - path), path);
      snprintf(name, sizeof(name), "%s", slash + 1);
   }
   else
   {
      dir[0] = 0;
      snprintf(name, sizeof(name), "%s", path);
   }
   IResMan* pResMan = AppGetObj(IResMan);
   if (!pResMan)
      return 0;
   IRes* pRes = IResMan_Bind(pResMan, name, RESTYPE_IMAGE, NULL, dir[0] ? dir : NULL, 0);
   SafeRelease(pResMan);
   if (!pRes)
      return 0;
   int ok = 0;
   if (grs_bitmap* bm = (grs_bitmap*)IRes_Lock(pRes))
   {
      if (bm->w > 0 && bm->h > 0)
      {
         uint32_t* px = (uint32_t*)malloc(size_t(bm->w) * bm->h * 4);
         if (px && DarkBitmapRGBA(bm, NULL, px))
         {
            *rgba = (unsigned char*)px;
            *w = bm->w;
            *h = bm->h;
            ok = 1;
         }
         else
            free(px);
      }
      IRes_Unlock(pRes);
   }
   SafeRelease(pRes);
   return ok;
}

int DarkBitmapRGBA(grs_bitmap* bm, const uchar* palette, uint32_t* rgba)
{
   Texture t;
   if (!read_texture(bm, t, palette))
      return 0;
   memcpy(rgba, t.px.data(), t.px.size() * 4);
   return 1;
}

namespace
{

bool read_texture(grs_bitmap* bm, Texture& out, const uchar* palette)
{
   if (!bm || bm->w <= 0 || bm->h <= 0)
      return false;
   out.w = bm->w;
   out.h = bm->h;
   out.px.assign(size_t(out.w) * out.h, 0xff808080u);
   if (const unsigned char* rgba = ResTrueColorFind(bm))
   {
      memcpy(out.px.data(), rgba, out.px.size() * 4);
      return true;
   }
   uchar* saved = bm->bits;
   if ((bm->flags & BMF_LOADED) && r3d_tmgr && r3d_tmgr->restore_bits)
      r3d_tmgr->restore_bits(bm);
   const uchar* bits = bm->bits;
   bool ok = bits != NULL;
   if (ok && bm->type == BMT_FLAT8)
   {
      const uchar* pal = palette ? palette : bm->align == 0 ? palmgr_bitmap_palette(bm) : NULL;
      if (!pal)
         pal = palmgr_get_pal(bm->align);
      if (!pal)
         pal = palmgr_get_pal(0);
      const bool trans = (bm->flags & BMF_TRANS) != 0;
      for (int y = 0; y < out.h; ++y)
         for (int x = 0; x < out.w; ++x)
         {
            const uchar i = bits[y * bm->row + x];
            if (trans && i == 0)
            {
               out.px[size_t(y) * out.w + x] = 0;
               continue;
            }
            out.px[size_t(y) * out.w + x] =
               pal ? (uint32_t(pal[i * 3]) | (uint32_t(pal[i * 3 + 1]) << 8) | (uint32_t(pal[i * 3 + 2]) << 16) |
                      0xff000000u)
                   : 0xff808080u;
         }
   }
   else if (ok && bm->type == BMT_FLAT16)
   {
      const int fmt = bm->flags & 0x700;
      for (int y = 0; y < out.h; ++y)
         for (int x = 0; x < out.w; ++x)
         {
            const ushort p = ((const ushort*)(bits + y * bm->row))[x];
            uint32_t r, g, b, a = 255;
            if (fmt == BMF_RGB_565)
            {
               r = ((p >> 11) & 31) * 255 / 31;
               g = ((p >> 5) & 63) * 255 / 63;
               b = (p & 31) * 255 / 31;
            }
            else if (fmt == BMF_RGB_4444)
            {
               a = ((p >> 12) & 15) * 17;
               r = ((p >> 8) & 15) * 17;
               g = ((p >> 4) & 15) * 17;
               b = (p & 15) * 17;
            }
            else
            {
               if (fmt == BMF_RGB_1555)
                  a = (p & 0x8000) ? 255 : 0;
               r = ((p >> 10) & 31) * 255 / 31;
               g = ((p >> 5) & 31) * 255 / 31;
               b = (p & 31) * 255 / 31;
            }
            if ((bm->flags & BMF_TRANS) && p == 0)
               a = 0;
            out.px[size_t(y) * out.w + x] = a ? (r | (g << 8) | (b << 16) | (a << 24)) : 0;
         }
   }
   else if (ok && bm->type == BMT_FLAT24)
   {
      for (int y = 0; y < out.h; ++y)
         for (int x = 0; x < out.w; ++x)
         {
            const uchar* p = bits + y * bm->row + x * 3;
            out.px[size_t(y) * out.w + x] = uint32_t(p[2]) | (uint32_t(p[1]) << 8) | (uint32_t(p[0]) << 16) | 0xff000000u;
         }
   }
   else
      ok = false;
   bm->bits = saved;
   return ok;
}

// the next polygon in the model's list (as md's hit detection walks them)
mds_pgon* next_pgon(const mds_model* m, mds_pgon* p)
{
   const int list = p->num * (int)sizeof(ushort);
   int offset = (int)sizeof(mds_pgon) + 2 * list;
   if ((p->type & MD_PGON_PRIM_MASK) == MD_PGON_PRIM_TMAP)
      offset += list;
   if (m->ver > 3)
      offset += (int)sizeof(mds_pgon_aux);
   return (mds_pgon*)((uchar*)p + offset);
}

struct Xform
{
   mxs_matrix mat;
   Vec vec;
};

Vec apply(const Xform& t, const Vec& v)
{
   mxs_vector in = { { v.x, v.y, v.z } }, out;
   mx_mat_mul_vec(&out, &t.mat, &in);
   return { out.el[0] + t.vec.x, out.el[1] + t.vec.y, out.el[2] + t.vec.z };
}

Xform compose(const Xform& parent, const mxs_trans& t)
{
   Xform r;
   mx_mul_mat(&r.mat, &parent.mat, &t.mat);
   r.vec = apply(parent, Vec{ t.vec.el[0], t.vec.el[1], t.vec.el[2] });
   return r;
}

void subobj_xforms(const mds_model* m, int i, const Xform& parent, std::vector<Xform>& out, int depth)
{
   const mds_subobj* subs = md_subobj_list(m);
   while (i >= 0 && i < m->subobjs && depth < 32)
   {
      const Xform here = subs[i].type == MD_SUB_NONE ? parent : compose(parent, subs[i].trans);
      out[i] = here;
      subobj_xforms(m, subs[i].child, here, out, depth + 1);
      i = subs[i].next;
   }
}

} // namespace

int DarkItemPicture(ObjID obj, int outW, int outH, int angle, BOOL fitTurning, uint32_t* rgba)
{
   int idx = -1;
   if (!rgba || outW <= 0 || outH <= 0 || !ObjGetModelNumber(obj, &idx) || idx < 0 ||
       objmodelGetModelType(idx) != OM_TYPE_MD)
      return 0;
   mds_model* m = (mds_model*)objmodelGetModel(idx);
   if (!m || m->verts == 0 || m->pgons == 0)
      return 0;

   // its textures, as the renderer would set them up for it
   objmodelSetupMdTextures(obj, m, idx);
   const mds_mat* mats = md_mat_list(m);
   std::vector<Texture> textures(MD_TAB_SIZE);
   std::vector<char> tried(MD_TAB_SIZE, 0);

   // its points, each through its subobject's place in the model
   std::vector<Xform> xf(std::max<int>(1, m->subobjs));
   Xform ident;
   mx_identity_mat(&ident.mat);
   ident.vec = { 0, 0, 0 };
   for (auto& x : xf)
      x = ident;
   if (m->subobjs > 0)
      subobj_xforms(m, 0, ident, xf, 0);
   const mxs_vector* pts = md_point_list(m);
   std::vector<Vec> world(m->verts);
   for (int i = 0; i < m->verts; ++i)
      world[i] = { pts[i].el[0], pts[i].el[1], pts[i].el[2] };
   const mds_subobj* subs = md_subobj_list(m);
   for (int s = 0; s < m->subobjs; ++s)
      for (int i = subs[s].point_start; i < subs[s].point_start + subs[s].point_num && i < m->verts; ++i)
         world[i] = apply(xf[s], Vec{ pts[i].el[0], pts[i].el[1], pts[i].el[2] });

   // the view: the camera turned about the item by angle, looking at it
   const float a = float(angle) / 65536.0f * 6.2831853f;
   const Vec toCam = { std::cos(a), std::sin(a), 0 };
   const Vec up = { 0, 0, 1 };
   const Vec right = cross(Vec{ -toCam.x, -toCam.y, 0 }, up);
   const Vec light = norm(Vec{ toCam.x * 0.7f - right.x * 0.4f, toCam.y * 0.7f - right.y * 0.4f, 0.65f });

   // its size on the picture: as large as it fits (a turning one, by its
   // reach in every direction, so it doesn't swell and shrink as it turns)
   const int kScale = 2;
   const int w = outW * kScale, h = outH * kScale;
   float minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f;
   if (fitTurning)
   {
      Vec c = { 0, 0, 0 };
      for (const Vec& p : world)
         c = { c.x + p.x, c.y + p.y, c.z + p.z };
      c = { c.x / world.size(), c.y / world.size(), c.z / world.size() };
      float reach = 0, low = 1e30f, high = -1e30f;
      for (const Vec& p : world)
      {
         reach = std::max(reach, std::sqrt((p.x - c.x) * (p.x - c.x) + (p.y - c.y) * (p.y - c.y)));
         low = std::min(low, p.z);
         high = std::max(high, p.z);
      }
      minX = dot(c, right) - reach;
      maxX = dot(c, right) + reach;
      minY = -high;
      maxY = -low;
   }
   else
      for (const Vec& p : world)
      {
         const float sx = dot(p, right), sy = -p.z;
         minX = std::min(minX, sx);
         maxX = std::max(maxX, sx);
         minY = std::min(minY, sy);
         maxY = std::max(maxY, sy);
      }
   const float spanX = std::max(maxX - minX, 1e-4f), spanY = std::max(maxY - minY, 1e-4f);
   const float scale = std::min(w * 0.9f / spanX, h * 0.9f / spanY);
   const float offX = w * 0.5f - (minX + maxX) * 0.5f * scale, offY = h * 0.5f - (minY + maxY) * 0.5f * scale;

   struct SP
   {
      float x, y, depth;
   };
   std::vector<SP> screen(m->verts);
   for (int i = 0; i < m->verts; ++i)
      screen[i] = { dot(world[i], right) * scale + offX, -world[i].z * scale + offY, dot(world[i], toCam) };

   std::vector<uint32_t> color(size_t(w) * h, 0);
   std::vector<float> zbuf(size_t(w) * h, -1e30f);
   const mds_uv* uvs = (const mds_uv*)((uchar*)m + m->uv_off);
   const int uvCount = int((m->vhot_off - m->uv_off) / sizeof(mds_uv));
   const uchar* gamePal = palmgr_get_pal(0);

   mds_pgon* p = (mds_pgon*)((uchar*)m + m->pgon_off);
   for (int n = 0; n < m->pgons; ++n, p = next_pgon(m, p))
   {
      const int prim = p->type & MD_PGON_PRIM_MASK;
      if (p->num < 3 || (prim != MD_PGON_PRIM_TMAP && prim != MD_PGON_PRIM_SOLID))
         continue;
      bool bad = false;
      for (int i = 0; i < p->num; ++i)
         bad = bad || p->verts[i] >= m->verts ||
               (prim == MD_PGON_PRIM_TMAP && p->verts[2 * p->num + i] >= uvCount);
      if (bad)
         continue;

      // its light: from its face, turned to the camera
      Vec nrm = norm(cross(sub(world[p->verts[1]], world[p->verts[0]]), sub(world[p->verts[2]], world[p->verts[0]])));
      if (dot(nrm, toCam) < 0)
         nrm = { -nrm.x, -nrm.y, -nrm.z };
      const float shade = 0.42f + 0.78f * std::max(0.0f, dot(nrm, light));

      const Texture* tex = nullptr;
      uint32_t solid = 0xff808080u;
      if (prim == MD_PGON_PRIM_TMAP)
      {
         const int t = p->data < MD_TAB_SIZE ? p->data : 0;
         if (!tried[t])
         {
            tried[t] = 1;
            read_texture((grs_bitmap*)mdd_vtext_tab[t], textures[t]);
         }
         if (!textures[t].px.empty())
            tex = &textures[t];
      }
      else
      {
         int ci = p->data;
         if ((p->type & MD_PGON_COLOR_MASK) == MD_PGON_COLOR_VCOL && mdd_vcolor_tab)
            ci = mdd_vcolor_tab[p->data];
         ci &= 0xff;
         if (gamePal)
            solid = uint32_t(gamePal[ci * 3]) | (uint32_t(gamePal[ci * 3 + 1]) << 8) |
                    (uint32_t(gamePal[ci * 3 + 2]) << 16) | 0xff000000u;
      }
      (void)mats;

      // a fan of triangles
      for (int k = 1; k + 1 < p->num; ++k)
      {
         const int vi[3] = { 0, k, k + 1 };
         SP s[3];
         float tu[3] = { 0, 0, 0 }, tv[3] = { 0, 0, 0 };
         for (int j = 0; j < 3; ++j)
         {
            s[j] = screen[p->verts[vi[j]]];
            if (tex)
            {
               const mds_uv& uv = uvs[p->verts[2 * p->num + vi[j]]];
               tu[j] = uv.u;
               tv[j] = uv.v;
            }
         }
         const float area = (s[1].x - s[0].x) * (s[2].y - s[0].y) - (s[2].x - s[0].x) * (s[1].y - s[0].y);
         if (std::fabs(area) < 1e-6f)
            continue;
         const int x0 = std::max(0, int(std::floor(std::min({ s[0].x, s[1].x, s[2].x }))));
         const int x1 = std::min(w - 1, int(std::ceil(std::max({ s[0].x, s[1].x, s[2].x }))));
         const int y0 = std::max(0, int(std::floor(std::min({ s[0].y, s[1].y, s[2].y }))));
         const int y1 = std::min(h - 1, int(std::ceil(std::max({ s[0].y, s[1].y, s[2].y }))));
         for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
            {
               const float px = x + 0.5f, py = y + 0.5f;
               const float b0 = ((s[1].x - px) * (s[2].y - py) - (s[2].x - px) * (s[1].y - py)) / area;
               const float b1 = ((s[2].x - px) * (s[0].y - py) - (s[0].x - px) * (s[2].y - py)) / area;
               const float b2 = 1.0f - b0 - b1;
               if (b0 < 0 || b1 < 0 || b2 < 0)
                  continue;
               const float z = b0 * s[0].depth + b1 * s[1].depth + b2 * s[2].depth;
               const size_t at = size_t(y) * w + x;
               if (z <= zbuf[at])
                  continue;
               uint32_t c = solid;
               if (tex)
               {
                  float u = b0 * tu[0] + b1 * tu[1] + b2 * tu[2];
                  float v = b0 * tv[0] + b1 * tv[1] + b2 * tv[2];
                  u -= std::floor(u);
                  v -= std::floor(v);
                  const int tx = std::min(tex->w - 1, int(u * tex->w));
                  const int ty = std::min(tex->h - 1, int(v * tex->h));
                  c = tex->px[size_t(ty) * tex->w + tx];
                  if ((c >> 24) < 128)
                     continue;   // (see-through: what's behind shows)
               }
               zbuf[at] = z;
               const uint32_t r = std::min(255u, uint32_t((c & 255) * shade));
               const uint32_t g = std::min(255u, uint32_t(((c >> 8) & 255) * shade));
               const uint32_t b = std::min(255u, uint32_t(((c >> 16) & 255) * shade));
               color[at] = r | (g << 8) | (b << 16) | 0xff000000u;
            }
      }
   }

   // each 2x2 averaged: smooth edges (premultiplied: the alpha its share covered)
   int drawn = 0;
   for (int oy = 0; oy < outH; ++oy)
      for (int ox = 0; ox < outW; ++ox)
      {
         uint32_t r = 0, g = 0, b = 0, cover = 0;
         for (int sy = 0; sy < kScale; ++sy)
            for (int sx = 0; sx < kScale; ++sx)
            {
               const uint32_t c = color[size_t(oy * kScale + sy) * w + ox * kScale + sx];
               if (!c)
                  continue;
               r += c & 255;
               g += (c >> 8) & 255;
               b += (c >> 16) & 255;
               ++cover;
            }
         const uint32_t all = kScale * kScale;
         rgba[size_t(oy) * outW + ox] = (r / all) | ((g / all) << 8) | ((b / all) << 16) | ((cover * 255 / all) << 24);
         drawn += cover > 0;
      }
   return drawn > 0;
}
