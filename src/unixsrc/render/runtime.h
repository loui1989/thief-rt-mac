#pragma once

#include <stdint.h>

bool DarkRenderOpen(int width, int height, const char *title);
void DarkRenderClose(void);
bool DarkRenderSetFullscreen(bool enabled);
void DarkRenderPresent(const void *pixels, int width, int height, int rowBytes,
                       int bitDepth, const uint8_t *palette);
bool DarkRenderPumpEvents(void);
bool DarkRenderPumpMovieEvents(void);
bool DarkRenderTakeResize(int *width, int *height);
void DarkRenderBeginApplicationFrame(void);
void DarkRenderEndApplicationFrame(void);
bool DarkRenderPresentMovieFrame(const void *rgba, int width, int height,
                                 int rowBytes);
void DarkRenderSetTitle(const char *title);
void DarkRenderShowCursor(bool show);
void DarkRenderSetMousePosition(int x, int y);
void DarkRenderSetRelativeMouse(bool enabled);
// The Remastered's menus (unixsrc/kexui): a full-window RGBA picture shown in
// place of the classic canvas while set (NULL: the canvas again), and a hook
// that sees each SDL event first (true: taken).
void DarkRenderSetUIFrame(const void *rgba, int width, int height);
// A picture over the game's view (the subtitles, the reticle): slot 0..3,
// straight (not premultiplied) RGBA pw x ph, shown at x, y (the window's
// drawable pixels, from its top left) w x h. Shown in play only, and only
// while set again each frame: gone a fifth of a second after the last (the
// game paused, a menu up). serial: the same while the pixels are the same
// (they are read again only when it changes); rgba null: gone now.
void DarkRenderSetHudLayer(int slot, const void *rgba, int pw, int ph, float x, float y, float w, float h,
                           unsigned serial);
// ... and one colour (0xAABBGGRR) over a part of the canvas, given as
// fractions of it (a script's: the water it puts the player's head under)
void DarkRenderSetHudFill(int slot, unsigned color, float left, float top, float right, float bottom);
// the window's focus, gained or lost (the Remastered menus' "mute when not in focus")
void DarkRenderSetFocusHook(void (*hook)(bool focused));
// (a test run: the menus' page shown, for its log -- testdriver.h)
void DarkRenderSetTestPageQuery(const char *(*topPage)(void));
void DarkRenderSetTestFinder(bool (*find)(const char *what, float *fx, float *fy));
void DarkRenderSetUIEventHook(bool (*hook)(const void *sdlEvent));
void DarkRenderGetDrawableSize(int *width, int *height);
void DarkRenderGetWindowSize(int *width, int *height);
// The renderer's own settings (the path tracer's panel, or OpenGL's), for the
// Remastered's option pages: the rows, their names, their values as text, a
// step either way (saved at once). Title: "Path tracer" or "OpenGL".
int DarkRenderOptionRows(void);
const char *DarkRenderOptionLabel(int row);
const char *DarkRenderOptionValue(int row);
void DarkRenderOptionChange(int row, int dir);
const char *DarkRenderOptionsTitle(void);
