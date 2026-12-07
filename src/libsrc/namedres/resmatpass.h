// A NewDark material's render passes (its .mtl's "render_pass { ... }"
// blocks), as the renderers draw them: each a layer over (or instead of) the
// image as the game draws it -- The Tarnished Mirror's flowing water, layers
// of its picture scrolling across each other, added on. Plain C.

#ifndef __RESMATPASS_H
#define __RESMATPASS_H

#define RES_MAT_MAX_PASSES 6

enum eResMatBlend
{
   kResMatOpaque = 0,     // no blend
   kResMatAlpha = 1,      // SRC_ALPHA INV_SRC_ALPHA
   kResMatAdd = 2,        // SRC_ALPHA ONE, ONE ONE
   kResMatMultiply = 3,   // DST_COLOR ZERO, ZERO SRC_COLOR
   kResMatBrighten = 4    // DST_COLOR ONE: the picture under it made brighter
};

typedef struct sResMatPass
{
   char  texture[96];            // a picture's resource path ("materials/noise"), "" the image's own ($TEXTURE)
   int   blend;                  // eResMatBlend
   float alpha;                  // 1 unless given
   float rgb[3];                 // 1 1 1 unless given
   float scrollU, scrollV;       // uv_mod SCROLL: texture widths a second
   float scaleU, scaleV;         // uv_mod SCALE
   float spin;                   // uv_mod SPIN: turns a second, round the middle
   int   environment;            // uv_source ENVIRONMENT (a reflection: not drawn)
   int   unlit;                  // shaded 0: not lit by the game's light
   int   incidence;              // alpha func INCIDENCE (a rim light by the view's angle: not drawn)
} sResMatPass;

#ifdef __cplusplus
extern "C" {
#endif
// The image's render passes (at most max) and whether the material is drawn by
// them alone (render_material_only 1). 0 if it has none.
int ResImageMaterialPasses(const void *bitmap, sResMatPass *out, int max, int *materialOnly);
#ifdef __cplusplus
}
#endif

#endif
