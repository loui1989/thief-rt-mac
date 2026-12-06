// The Remastered menus' software renderer (kexui_raster.h).
#include "kexui_raster.h"

#include <RmlUi/Core/Log.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include "../../3rdparty/bcdec/bcdec.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_GIF
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_HDR
#include "../../3rdparty/stb/stb_image.h"

namespace kexui {

namespace {

inline uint32_t pack(unsigned r, unsigned g, unsigned b, unsigned a)
{
   return r | (g << 8) | (b << 16) | (a << 24);
}

inline uint32_t premultiply(uint32_t c)
{
   const unsigned a = c >> 24;
   if (a == 255)
      return c;
   const unsigned r = (c & 0xff) * a / 255, g = ((c >> 8) & 0xff) * a / 255, b = ((c >> 16) & 0xff) * a / 255;
   return pack(r, g, b, a);
}

std::vector<uint8_t> read_file(const std::string &path)
{
   std::vector<uint8_t> data;
   FILE *f = fopen(path.c_str(), "rb");
   if (!f)
      return data;
   fseek(f, 0, SEEK_END);
   const long n = ftell(f);
   fseek(f, 0, SEEK_SET);
   if (n > 0) {
      data.resize(size_t(n));
      if (fread(data.data(), 1, data.size(), f) != data.size())
         data.clear();
   }
   fclose(f);
   return data;
}

// A DDS: BC7, BC1-3 or plain RGBA, with the mips it carries.
bool load_dds(const std::vector<uint8_t> &d, Image &out)
{
   if (d.size() < 128 || memcmp(d.data(), "DDS ", 4) != 0)
      return false;
   auto u32 = [&d](size_t at) { uint32_t v; memcpy(&v, &d[at], 4); return v; };
   const int h = int(u32(12)), w = int(u32(16));
   int mips = int(std::max(1u, u32(28)));
   const uint32_t pfFlags = u32(80), fourcc = u32(84), bits = u32(88);
   size_t at = 128;
   enum { kNone, kBC1, kBC2, kBC3, kBC7, kRGBA, kBGRA } fmt = kNone;
   if (fourcc == 0x30315844u) {   // "DX10"
      const uint32_t dxgi = u32(128);
      at = 148;
      switch (dxgi) {
         case 98: case 99: fmt = kBC7; break;
         case 71: case 72: fmt = kBC1; break;
         case 74: case 75: fmt = kBC2; break;
         case 77: case 78: fmt = kBC3; break;
         case 28: case 29: fmt = kRGBA; break;
         case 87: case 91: fmt = kBGRA; break;
         default: break;
      }
   } else if (fourcc == 0x31545844u) fmt = kBC1;   // DXT1
   else if (fourcc == 0x33545844u) fmt = kBC2;     // DXT3
   else if (fourcc == 0x35545844u) fmt = kBC3;     // DXT5
   else if ((pfFlags & 0x40) && bits == 32) fmt = u32(92) == 0xff ? kRGBA : kBGRA;
   if (fmt == kNone || w <= 0 || h <= 0)
      return false;
   out.w = w;
   out.h = h;
   out.levels.clear();
   int lw = w, lh = h;
   for (int m = 0; m < mips; ++m) {
      std::vector<uint32_t> px(size_t(lw) * lh);
      if (fmt == kRGBA || fmt == kBGRA) {
         const size_t n = size_t(lw) * lh * 4;
         if (at + n > d.size())
            break;
         for (size_t i = 0; i < size_t(lw) * lh; ++i) {
            const uint8_t *s = &d[at + i * 4];
            px[i] = fmt == kRGBA ? pack(s[0], s[1], s[2], s[3]) : pack(s[2], s[1], s[0], s[3]);
         }
         at += n;
      } else {
         const int bw = (lw + 3) / 4, bh = (lh + 3) / 4;
         const size_t blockBytes = fmt == kBC1 ? 8 : 16;
         if (at + blockBytes * bw * bh > d.size())
            break;
         uint8_t block[64];
         for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx) {
               const uint8_t *src = &d[at];
               at += blockBytes;
               switch (fmt) {
                  case kBC1: bcdec_bc1(src, block, 16); break;
                  case kBC2: bcdec_bc2(src, block, 16); break;
                  case kBC3: bcdec_bc3(src, block, 16); break;
                  default: bcdec_bc7(src, block, 16); break;
               }
               for (int y = 0; y < 4; ++y)
                  for (int x = 0; x < 4; ++x) {
                     const int px_ = bx * 4 + x, py_ = by * 4 + y;
                     if (px_ < lw && py_ < lh) {
                        const uint8_t *c = &block[(y * 4 + x) * 4];
                        px[size_t(py_) * lw + px_] = pack(c[0], c[1], c[2], c[3]);
                     }
                  }
            }
      }
      for (auto &c : px)
         c = premultiply(c);
      out.levels.push_back(std::move(px));
      if (lw == 1 && lh == 1)
         break;
      lw = std::max(1, lw / 2);
      lh = std::max(1, lh / 2);
   }
   if (out.levels.empty())
      return false;
   if (out.levels.size() == 1)
      BuildMips(out);
   return true;
}

} // namespace

void BuildMips(Image &img)
{
   img.levels.resize(1);
   int w = img.w, h = img.h;
   while (w > 1 || h > 1) {
      const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
      const std::vector<uint32_t> &s = img.levels.back();
      std::vector<uint32_t> d(size_t(nw) * nh);
      for (int y = 0; y < nh; ++y)
         for (int x = 0; x < nw; ++x) {
            unsigned acc[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; ++k) {
               const int sx = std::min(w - 1, x * 2 + (k & 1)), sy = std::min(h - 1, y * 2 + (k >> 1));
               const uint32_t c = s[size_t(sy) * w + sx];
               for (int i = 0; i < 4; ++i)
                  acc[i] += (c >> (i * 8)) & 0xff;
            }
            d[size_t(y) * nw + x] = pack((acc[0] + 2) / 4, (acc[1] + 2) / 4, (acc[2] + 2) / 4, (acc[3] + 2) / 4);
         }
      img.levels.push_back(std::move(d));
      w = nw;
      h = nh;
   }
}

bool LoadImageFile(const std::string &path, Image &out)
{
   const std::vector<uint8_t> data = read_file(path);
   return !data.empty() && LoadImageData(data.data(), data.size(), out);
}

bool LoadImageData(const unsigned char *bytes, size_t size, Image &out)
{
   if (!bytes || !size)
      return false;
   const std::vector<uint8_t> data(bytes, bytes + size);
   if (load_dds(data, out))
      return true;
   int w = 0, h = 0, n = 0;
   stbi_uc *px = stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &n, 4);
   if (!px)
      return false;
   out.w = w;
   out.h = h;
   out.levels.assign(1, std::vector<uint32_t>(size_t(w) * h));
   for (size_t i = 0; i < size_t(w) * h; ++i)
      out.levels[0][i] = premultiply(pack(px[i * 4], px[i * 4 + 1], px[i * 4 + 2], px[i * 4 + 3]));
   stbi_image_free(px);
   BuildMips(out);
   return true;
}

void SoftwareRenderer::Begin(int width, int height)
{
   if (width != m_w || height != m_h) {
      m_w = width;
      m_h = height;
      m_fb.assign(size_t(width) * height, 0);
      m_mask.assign(size_t(width) * height, 0);
   } else
      std::fill(m_fb.begin(), m_fb.end(), 0u);
   m_maskOn = false;
   m_scissorOn = false;
   m_transformOn = false;
}

Rml::TextureHandle SoftwareRenderer::CreateDynamicTexture(int w, int h)
{
   Image *img = new Image;
   img->w = w;
   img->h = h;
   img->dynamic = true;
   img->levels.assign(1, std::vector<uint32_t>(size_t(w) * h, 0xff000000u));
   return Rml::TextureHandle(img);
}

void SoftwareRenderer::UpdateDynamicTexture(Rml::TextureHandle t, const uint32_t *rgba, int w, int h)
{
   Image *img = reinterpret_cast<Image *>(t);
   if (!img || !rgba)
      return;
   img->w = w;
   img->h = h;
   img->levels.resize(1);
   img->levels[0].assign(rgba, rgba + size_t(w) * h);
}

Rml::CompiledGeometryHandle SoftwareRenderer::CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                              Rml::Span<const int> indices)
{
   Geometry *g = new Geometry;
   g->vertices.assign(vertices.begin(), vertices.end());
   g->indices.assign(indices.begin(), indices.end());
   return Rml::CompiledGeometryHandle(g);
}

void SoftwareRenderer::ReleaseGeometry(Rml::CompiledGeometryHandle geometry)
{
   // (after the frame's drawing: its triangles may still be waiting)
   m_deadGeometry.push_back(reinterpret_cast<Geometry *>(geometry));
}

void SoftwareRenderer::RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                                      Rml::TextureHandle texture)
{
   if (geometry)
      Draw(*reinterpret_cast<Geometry *>(geometry), translation, reinterpret_cast<const Image *>(texture),
           Target::Colour, 0);
}

Rml::TextureHandle SoftwareRenderer::LoadTexture(Rml::Vector2i &dimensions, const Rml::String &source)
{
   Image *img = new Image;
   std::string data;
   if (!(read ? read(source, data) : false) ||
       !LoadImageData(reinterpret_cast<const unsigned char *>(data.data()), data.size(), *img)) {
      Rml::Log::Message(Rml::Log::LT_WARNING, "Remastered menus: image %s not read", source.c_str());
      delete img;
      return 0;
   }
   dimensions = {img->w, img->h};
   return Rml::TextureHandle(img);
}

Rml::TextureHandle SoftwareRenderer::GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions)
{
   Image *img = new Image;
   img->w = dimensions.x;
   img->h = dimensions.y;
   img->levels.assign(1, std::vector<uint32_t>(size_t(img->w) * img->h));
   memcpy(img->levels[0].data(), source.data(), std::min(source.size(), img->levels[0].size() * 4));
   BuildMips(*img);
   return Rml::TextureHandle(img);
}

void SoftwareRenderer::ReleaseTexture(Rml::TextureHandle texture)
{
   m_deadImages.push_back(reinterpret_cast<Image *>(texture));
}

void SoftwareRenderer::EnableScissorRegion(bool enable) { m_scissorOn = enable; }
void SoftwareRenderer::SetScissorRegion(Rml::Rectanglei region) { m_scissor = region; }
void SoftwareRenderer::EnableClipMask(bool enable) { m_maskOn = enable; }

void SoftwareRenderer::RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry,
                                        Rml::Vector2f translation)
{
   if (!geometry)
      return;
   const Geometry &g = *reinterpret_cast<Geometry *>(geometry);
   const bool wasOn = m_maskOn;
   switch (operation) {
      case Rml::ClipMaskOperation::Set:
         m_tris.push_back(Tri{});
         m_tris.back().fill = 0;
         m_maskOn = false;
         Draw(g, translation, nullptr, Target::Mask, 1);
         m_maskRef = 1;
         break;
      case Rml::ClipMaskOperation::SetInverse:
         m_tris.push_back(Tri{});
         m_tris.back().fill = 1;
         m_maskOn = false;
         Draw(g, translation, nullptr, Target::Mask, 0);
         m_maskRef = 1;
         break;
      case Rml::ClipMaskOperation::Intersect:
         // (where the mask is as it should be, one more: the rest drops out)
         m_maskOn = true;
         Draw(g, translation, nullptr, Target::Mask, uint8_t(m_maskRef + 1));
         ++m_maskRef;
         break;
   }
   m_maskOn = wasOn;
}

void SoftwareRenderer::SetTransform(const Rml::Matrix4f *transform)
{
   m_transformOn = transform != nullptr;
   if (transform) {
      // (column-major, as RmlUi keeps them by default)
      const float *d = transform->data();
      memcpy(m_transform, d, sizeof(m_transform));
   }
}


void SoftwareRenderer::Draw(const Geometry &g, Rml::Vector2f translation, const Image *tex, Target target,
                            uint8_t maskValue)
{
   if (m_w <= 0 || m_h <= 0)
      return;
   int clipX0 = 0, clipY0 = 0, clipX1 = m_w, clipY1 = m_h;
   if (m_scissorOn) {
      clipX0 = std::max(clipX0, m_scissor.Left());
      clipY0 = std::max(clipY0, m_scissor.Top());
      clipX1 = std::min(clipX1, m_scissor.Right());
      clipY1 = std::min(clipY1, m_scissor.Bottom());
   }
   if (clipX0 >= clipX1 || clipY0 >= clipY1)
      return;
   const bool textured = tex && !tex->levels.empty() && tex->w > 0 && tex->h > 0;

   struct V { float x, y, c[4], u, v; };
   auto vert = [&](const Rml::Vertex &s) {
      V o;
      float x = s.position.x + translation.x, y = s.position.y + translation.y;
      if (m_transformOn) {
         const float *m = m_transform;
         const float tx = m[0] * x + m[4] * y + m[12];
         const float ty = m[1] * x + m[5] * y + m[13];
         const float tw = m[3] * x + m[7] * y + m[15];
         x = tw != 0 ? tx / tw : tx;
         y = tw != 0 ? ty / tw : ty;
      }
      o.x = x;
      o.y = y;
      o.c[0] = s.colour.red;
      o.c[1] = s.colour.green;
      o.c[2] = s.colour.blue;
      o.c[3] = s.colour.alpha;
      o.u = s.tex_coord.x;
      o.v = s.tex_coord.y;
      return o;
   };

   for (size_t i = 0; i + 2 < g.indices.size(); i += 3) {
      V p[3] = {vert(g.vertices[size_t(g.indices[i])]), vert(g.vertices[size_t(g.indices[i + 1])]),
                vert(g.vertices[size_t(g.indices[i + 2])])};
      float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
      if (std::fabs(area) < 1e-6f)
         continue;
      if (area < 0) {
         std::swap(p[1], p[2]);
         area = -area;
      }
      Tri t;
      t.x0 = std::max(clipX0, int(std::floor(std::min({p[0].x, p[1].x, p[2].x}))));
      t.x1 = std::min(clipX1, int(std::ceil(std::max({p[0].x, p[1].x, p[2].x}))));
      t.y0 = std::max(clipY0, int(std::floor(std::min({p[0].y, p[1].y, p[2].y}))));
      t.y1 = std::min(clipY1, int(std::ceil(std::max({p[0].y, p[1].y, p[2].y}))));
      if (t.x0 >= t.x1 || t.y0 >= t.y1)
         continue;
      for (int k = 0; k < 3; ++k) {
         const V &a = p[(k + 1) % 3], &b = p[(k + 2) % 3];
         t.A[k] = a.y - b.y;
         t.B[k] = b.x - a.x;
         t.C[k] = a.x * b.y - a.y * b.x;
         // (top-left rule: a pixel on an edge is the top or left edge's)
         const bool topLeft = (t.A[k] > 0) || (t.A[k] == 0 && t.B[k] < 0);
         t.bias[k] = topLeft ? 0.0f : -1e-5f;
      }
      const float inv = 1.0f / area;
      auto plane = [&](float a0, float a1, float a2, float out[3]) {
         out[0] = (t.A[0] * a0 + t.A[1] * a1 + t.A[2] * a2) * inv;
         out[1] = (t.B[0] * a0 + t.B[1] * a1 + t.B[2] * a2) * inv;
         out[2] = (t.C[0] * a0 + t.C[1] * a1 + t.C[2] * a2) * inv;
      };
      for (int c = 0; c < 4; ++c)
         plane(p[0].c[c], p[1].c[c], p[2].c[c], t.col[c]);
      plane(p[0].u, p[1].u, p[2].u, t.uv[0]);
      plane(p[0].v, p[1].v, p[2].v, t.uv[1]);
      t.flat = true;
      for (int c = 0; c < 4; ++c)
         t.flat = t.flat && t.col[c][0] == 0 && t.col[c][1] == 0;
      t.tex = textured ? tex : nullptr;
      t.level = 0;
      if (textured) {
         const float sx = std::sqrt(t.uv[0][0] * t.uv[0][0] * tex->w * tex->w + t.uv[1][0] * t.uv[1][0] * tex->h * tex->h);
         const float sy = std::sqrt(t.uv[0][1] * t.uv[0][1] * tex->w * tex->w + t.uv[1][1] * t.uv[1][1] * tex->h * tex->h);
         const float rho = std::max(sx, sy);
         if (rho > 1.0f)
            t.level = std::min(int(tex->levels.size()) - 1, int(std::floor(std::log2(rho))));
      }
      t.target = target;
      t.maskOn = m_maskOn;
      t.maskRef = m_maskRef;
      t.maskValue = maskValue;
      t.fill = -1;
      m_tris.push_back(t);
   }
}

void SoftwareRenderer::FillBand(int by0, int by1)
{
   for (const Tri &t : m_tris) {
      if (t.fill >= 0) {
         std::fill(m_mask.begin() + size_t(by0) * m_w, m_mask.begin() + size_t(by1) * m_w, uint8_t(t.fill));
         continue;
      }
      const int y0 = std::max(t.y0, by0), y1 = std::min(t.y1, by1);
      if (y0 >= y1)
         continue;
      const Image *tex = t.tex;
      const std::vector<uint32_t> *px = tex ? &tex->levels[size_t(t.level)] : nullptr;
      const int tw = tex ? std::max(1, tex->w >> t.level) : 0, th = tex ? std::max(1, tex->h >> t.level) : 0;
      for (int y = y0; y < y1; ++y) {
         const float py = y + 0.5f;
         uint32_t *row = &m_fb[size_t(y) * m_w];
         uint8_t *mrow = &m_mask[size_t(y) * m_w];
         // the span of this row inside all three edges
         float lo = float(t.x0), hi = float(t.x1);
         bool empty = false;
         for (int k = 0; k < 3 && !empty; ++k) {
            // A x + (B py + C + bias) >= 0, at x + 0.5
            const float c = t.B[k] * py + t.C[k] + t.bias[k];
            if (t.A[k] > 0)
               lo = std::max(lo, -c / t.A[k] - 0.5f);
            else if (t.A[k] < 0)
               hi = std::min(hi, -c / t.A[k] - 0.5f + 1.0f);
            else if (c < 0)
               empty = true;
         }
         if (empty)
            continue;
         int xs = std::max(t.x0, int(std::ceil(lo - 1e-4f))), xe = std::min(t.x1, int(std::floor(hi + 1e-4f)));
         // (the exact test at the span's ends: the solve above is a hair loose)
         auto inside = [&](int x) {
            const float pxf = x + 0.5f;
            for (int k = 0; k < 3; ++k)
               if (t.A[k] * pxf + t.B[k] * py + t.C[k] + t.bias[k] < 0)
                  return false;
            return true;
         };
         while (xs < xe && !inside(xs))
            ++xs;
         while (xe > xs && !inside(xe - 1))
            --xe;
         if (xs >= xe)
            continue;
         if (t.target == Target::Mask) {
            for (int x = xs; x < xe; ++x)
               if (!t.maskOn || mrow[x] == t.maskRef)
                  mrow[x] = t.maskValue;
            continue;
         }
         const float fx0 = xs + 0.5f;
         float cr = t.col[0][0] * fx0 + t.col[0][1] * py + t.col[0][2];
         float cg = t.col[1][0] * fx0 + t.col[1][1] * py + t.col[1][2];
         float cb = t.col[2][0] * fx0 + t.col[2][1] * py + t.col[2][2];
         float ca = t.col[3][0] * fx0 + t.col[3][1] * py + t.col[3][2];
         float u = t.uv[0][0] * fx0 + t.uv[0][1] * py + t.uv[0][2];
         float v = t.uv[1][0] * fx0 + t.uv[1][1] * py + t.uv[1][2];
         const float du = t.uv[0][0], dv = t.uv[1][0];
         for (int x = xs; x < xe; ++x, u += du, v += dv) {
            float r = cr, gg = cg, b = cb, a = ca;
            if (!t.flat) {
               const float k = float(x - xs);
               r = cr + t.col[0][0] * k;
               gg = cg + t.col[1][0] * k;
               b = cb + t.col[2][0] * k;
               a = ca + t.col[3][0] * k;
            }
            if (t.maskOn && mrow[x] != t.maskRef)
               continue;
            if (px) {
               // bilinear, in 8-bit fixed point
               const int fxi = int((u * tw - 0.5f) * 256.0f + 65536.0f * 256.0f) - 65536 * 256;
               const int fyi = int((v * th - 0.5f) * 256.0f + 65536.0f * 256.0f) - 65536 * 256;
               int x0 = fxi >> 8, y0 = fyi >> 8;
               const unsigned wx = unsigned(fxi & 255), wy = unsigned(fyi & 255);
               const int x1 = std::min(tw - 1, std::max(0, x0 + 1)), y1 = std::min(th - 1, std::max(0, y0 + 1));
               x0 = std::min(tw - 1, std::max(0, x0));
               y0 = std::min(th - 1, std::max(0, y0));
               const uint32_t c00 = (*px)[size_t(y0) * tw + x0], c10 = (*px)[size_t(y0) * tw + x1];
               const uint32_t c01 = (*px)[size_t(y1) * tw + x0], c11 = (*px)[size_t(y1) * tw + x1];
               if ((c00 | c10 | c01 | c11) == 0)
                  continue;
               // (two channels at once: 0x00ff00ff lanes)
               auto mix = [](uint32_t p, uint32_t q, unsigned w) {
                  const uint32_t rb = ((p & 0x00ff00ffu) * (256 - w) + (q & 0x00ff00ffu) * w) >> 8;
                  const uint32_t ga = (((p >> 8) & 0x00ff00ffu) * (256 - w) + ((q >> 8) & 0x00ff00ffu) * w) >> 8;
                  return (rb & 0x00ff00ffu) | ((ga & 0x00ff00ffu) << 8);
               };
               const uint32_t c = mix(mix(c00, c10, wx), mix(c01, c11, wx), wy);
               r = r * float(c & 0xff) * (1.0f / 255.0f);
               gg = gg * float((c >> 8) & 0xff) * (1.0f / 255.0f);
               b = b * float((c >> 16) & 0xff) * (1.0f / 255.0f);
               a = a * float(c >> 24) * (1.0f / 255.0f);
            }
            if (a <= 0.5f && r <= 0.5f && gg <= 0.5f && b <= 0.5f)
               continue;
            if (a >= 254.5f) {
               auto c8 = [](float q) { return unsigned(std::min(255.0f, q + 0.5f)); };
               row[x] = pack(c8(r), c8(gg), c8(b), 255);
               continue;
            }
            const uint32_t d = row[x];
            const unsigned k = 255 - unsigned(a + 0.5f);
            auto c8 = [](float q) { return unsigned(std::min(255.0f, std::max(0.0f, q + 0.5f))); };
            const unsigned dr = (d & 0xff) * k / 255, dg = ((d >> 8) & 0xff) * k / 255,
                           db = ((d >> 16) & 0xff) * k / 255, da = (d >> 24) * k / 255;
            row[x] = pack(std::min(255u, c8(r) + dr), std::min(255u, c8(gg) + dg), std::min(255u, c8(b) + db),
                          std::min(255u, c8(a) + da));
         }
      }
   }
}

void SoftwareRenderer::Finish()
{
   if (m_w <= 0 || m_h <= 0 || m_tris.empty()) {
      m_tris.clear();
   } else {
      unsigned n = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
      n = std::min<unsigned>(n, unsigned(m_h / 16 + 1));
      if (n <= 1)
         FillBand(0, m_h);
      else {
         // bands of rows: each thread draws every triangle's part in its own
         std::vector<std::thread> threads;
         const int step = (m_h + int(n) - 1) / int(n);
         for (unsigned i = 1; i < n; ++i) {
            const int y0 = int(i) * step, y1 = std::min(m_h, y0 + step);
            if (y0 < y1)
               threads.emplace_back([this, y0, y1] { FillBand(y0, y1); });
         }
         FillBand(0, std::min(m_h, step));
         for (auto &th : threads)
            th.join();
      }
      m_tris.clear();
   }
   for (Geometry *g : m_deadGeometry)
      delete g;
   m_deadGeometry.clear();
   for (Image *i : m_deadImages)
      delete i;
   m_deadImages.clear();
}

} // namespace kexui
