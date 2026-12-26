#ifndef __RESPANELPIC_H
#define __RESPANELPIC_H

// The classic panels' pictures in high resolution (the books and scrolls of
// Thief Gold Remastered: 1280 x 960, their .mtl's "ui_scale 640 480" saying
// the size they stand for). A panel is drawn on a canvas of 640 x 480: the
// image is brought down to that as it is loaded (ResImageUiScale, dds.cpp),
// the full one kept here, and what the panel's canvas has over its picture
// -- the text, the cursor -- is put over the full one as it is shown.
//
//   PanelPicNote    an image's full picture, as it is loaded (resimage.cpp)
//   PanelPicShow    a panel's picture is up, or (NULL) none (panlmode.cpp)
//   PanelPicCompose the canvas over it (opengl.cpp, rtgl1.cpp)

#include <atomic>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace respanelpic
{
   struct Pic { const void *bitmap; unsigned char *rgba; int w, h; };
   enum { kPics = 12 };
   inline Pic *Pics() { static Pic pics[kPics]; return pics; }
   inline int &Next() { static int next = 0; return next; }
   inline std::atomic_flag &Lock() { static std::atomic_flag lock = ATOMIC_FLAG_INIT; return lock; }
   struct Guard
   {
      Guard() { while (Lock().test_and_set(std::memory_order_acquire)) {} }
      ~Guard() { Lock().clear(std::memory_order_release); }
   };

   // the one shown: the full picture, the panel's own (as RGB), what the
   // canvas last held and how far that is from the panel's own
   struct Shown
   {
      unsigned char *hd, *low;
      int hw, hh, w, h;
      uint16_t *canvas;
      int16_t *over;
      unsigned char *any;       // a row with anything over the picture
      unsigned char *changed;   // a row changed since last composed
      unsigned generation;
   };
   inline Shown &Up() { static Shown up; return up; }

   inline void Rgb565(unsigned p, int *rgb)
   {
      rgb[0] = (int)((p >> 11) & 31) * 255 / 31;
      rgb[1] = (int)((p >> 5) & 63) * 255 / 63;
      rgb[2] = (int)(p & 31) * 255 / 31;
   }
}

// takes ownership of rgba (malloc'd)
inline void PanelPicNote(const void *bitmap, unsigned char *rgba, int w, int h)
{
   using namespace respanelpic;
   Guard guard;
   Pic *p = Pics();
   int at = -1;
   for (int i = 0; i < kPics && at < 0; ++i)
      if (p[i].bitmap == bitmap)
         at = i;
   for (int i = 0; i < kPics && at < 0; ++i)
      if (!p[i].bitmap)
         at = i;
   if (at < 0)
      at = Next()++ % kPics;
   free(p[at].rgba);
   p[at].bitmap = bitmap;
   p[at].rgba = rgba;
   p[at].w = w;
   p[at].h = h;
}

inline void PanelPicForget(const void *bitmap)
{
   using namespace respanelpic;
   Guard guard;
   Pic *p = Pics();
   for (int i = 0; i < kPics; ++i)
      if (bitmap && p[i].bitmap == bitmap)
      {
         free(p[i].rgba);
         memset(&p[i], 0, sizeof(p[i]));
      }
}

// The panel's picture (its 16-bit pixels, RGB565 or the format its flags
// say: 0 565, 1 1555, 2 4444), at the canvas's top left; NULL: none.
inline void PanelPicShow(const void *bitmap, const void *bits, int row, int w, int h, int format)
{
   using namespace respanelpic;
   Guard guard;
   Shown &s = Up();
   free(s.hd); free(s.low); free(s.canvas); free(s.over); free(s.any); free(s.changed);
   const unsigned generation = s.generation + 1;
   memset(&s, 0, sizeof(s));
   s.generation = generation;
   const Pic *pic = NULL;
   for (int i = 0; i < kPics; ++i)
      if (bitmap && Pics()[i].bitmap == bitmap)
         pic = &Pics()[i];
   if (!pic || !bits || w < 2 || h < 2)
      return;
   const size_t n = (size_t)w * h, hn = (size_t)pic->w * pic->h * 4;
   s.hd = (unsigned char *)malloc(hn);
   s.low = (unsigned char *)malloc(n * 3);
   s.canvas = (uint16_t *)calloc(n, 2);
   s.over = (int16_t *)calloc(n * 3, 2);
   s.any = (unsigned char *)calloc((size_t)h, 1);
   s.changed = (unsigned char *)calloc((size_t)h, 1);
   if (!s.hd || !s.low || !s.canvas || !s.over || !s.any || !s.changed)
      return;   // (hw 0: not shown; freed at the next)
   memcpy(s.hd, pic->rgba, hn);
   for (int y = 0; y < h; ++y)
   {
      const uint16_t *src = (const uint16_t *)((const unsigned char *)bits + (size_t)y * row);
      for (int x = 0; x < w; ++x)
      {
         const unsigned p = src[x];
         int c[3];
         if (format == 1)
         {
            c[0] = (int)((p >> 10) & 31) * 255 / 31;
            c[1] = (int)((p >> 5) & 31) * 255 / 31;
            c[2] = (int)(p & 31) * 255 / 31;
         }
         else if (format == 2)
         {
            c[0] = (int)((p >> 8) & 15) * 17;
            c[1] = (int)((p >> 4) & 15) * 17;
            c[2] = (int)(p & 15) * 17;
         }
         else
            Rgb565(p, c);
         for (int k = 0; k < 3; ++k)
            s.low[((size_t)y * w + x) * 3 + k] = (unsigned char)c[k];
      }
   }
   s.w = w;
   s.h = h;
   s.hw = pic->w;
   s.hh = pic->h;
}

// The canvas (RGB565) put over the full picture, into out (RGBA, *ow x *oh:
// room made by `room`, which gives the buffer for that many bytes, the same
// one while the size is). 0: no picture is up; 1: up, nothing changed since
// *generation's last; 2: out written.
template <class Room>
inline int PanelPicCompose(const void *pixels, int w, int h, int rowBytes, unsigned *generation, int *ow, int *oh,
                           Room room)
{
   using namespace respanelpic;
   Guard guard;
   Shown &s = Up();
   if (!s.hw || w != s.w || h != s.h || !pixels)
      return 0;
   *ow = s.hw;
   *oh = s.hh;
   const bool all = *generation != s.generation;
   bool changed = all;
   memset(s.changed, all ? 1 : 0, (size_t)h);
   for (int y = 0; y < h; ++y)
   {
      const uint16_t *src = (const uint16_t *)((const unsigned char *)pixels + (size_t)y * rowBytes);
      uint16_t *kept = s.canvas + (size_t)y * w;
      if (!all && memcmp(src, kept, (size_t)w * 2) == 0)
         continue;
      memcpy(kept, src, (size_t)w * 2);
      s.changed[y] = 1;
      changed = true;
      s.any[y] = 0;
      const unsigned char *low = s.low + (size_t)y * w * 3;
      int16_t *over = s.over + (size_t)y * w * 3;
      for (int x = 0; x < w; ++x, low += 3, over += 3)
      {
         int c[3];
         Rgb565(src[x], c);
         const int d[3] = { c[0] - low[0], c[1] - low[1], c[2] - low[2] };
         // (a step of 16 bits' rounding is the picture itself)
         const bool same = abs(d[0]) <= 9 && abs(d[1]) <= 9 && abs(d[2]) <= 9;
         for (int k = 0; k < 3; ++k)
            over[k] = (int16_t)(same ? 0 : d[k]);
         if (!same)
            s.any[y] = 1;
      }
   }
   *generation = s.generation;
   if (!changed)
      return 1;
   unsigned char *out = room((size_t)s.hw * s.hh * 4);
   for (int Y = 0; Y < s.hh; ++Y)
   {
      const float fy = (Y + 0.5f) * h / s.hh - 0.5f;
      int y0 = (int)floorf(fy);
      const int wy = (int)((fy - y0) * 256.0f);
      const int y1 = y0 + 1 >= h ? h - 1 : y0 + 1;
      if (y0 < 0) y0 = 0;
      if (!s.changed[y0] && !s.changed[y1])
         continue;
      unsigned char *dst = out + (size_t)Y * s.hw * 4;
      memcpy(dst, s.hd + (size_t)Y * s.hw * 4, (size_t)s.hw * 4);
      const int16_t *a = s.over + (size_t)y0 * w * 3, *b = s.over + (size_t)y1 * w * 3;
      const bool any = s.any[y0] || s.any[y1];
      for (int X = 0; X < s.hw; ++X, dst += 4)
      {
         dst[3] = 255;
         if (!any)
            continue;
         const float fx = (X + 0.5f) * w / s.hw - 0.5f;
         int x0 = (int)floorf(fx);
         const int wx = (int)((fx - x0) * 256.0f);
         const int x1 = x0 + 1 >= w ? w - 1 : x0 + 1;
         if (x0 < 0) x0 = 0;
         for (int k = 0; k < 3; ++k)
         {
            const int top = a[x0 * 3 + k] * (256 - wx) + a[x1 * 3 + k] * wx;
            const int low = b[x0 * 3 + k] * (256 - wx) + b[x1 * 3 + k] * wx;
            const int v = dst[k] + (top * (256 - wy) + low * wy) / 65536;
            dst[k] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
         }
      }
   }
   return 2;
}

#endif
