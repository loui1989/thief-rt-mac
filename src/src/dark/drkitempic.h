// drkitempic.h: an item's picture (its model, drawn in software into RGBA:
// alpha premultiplied, 0 where nothing is) for the Remastered menus' pages.
#pragma once
#ifndef __DRKITEMPIC_H
#define __DRKITEMPIC_H

#include <lg.h>
#include <objtype.h>
#include <stdint.h>

// Seen from angle (0..65535, about its upright axis); fitTurning: sized by
// its reach in every direction (a picture that turns keeps its size), else
// as large as it fits this way round. FALSE if it has no model to draw.
EXTERN int DarkItemPicture(ObjID obj, int w, int h, int angle, BOOL fitTurning, uint32_t* rgba);

// A bitmap's pixels as RGBA (bm->w x bm->h, not premultiplied: alpha 0 or
// 255), an 8-bit one through palette (NULL: its own); FALSE if unreadable.
#ifdef __cplusplus
struct grs_bitmap;
#endif
EXTERN int DarkBitmapRGBA(struct grs_bitmap* bm, const uchar* palette, uint32_t* rgba);

#endif
