#pragma once

bool MovieBackendPlaySynchronous(const char *legacyPath, int volume);

// The game's drawing over a cutscene's frames (its subtitles): begin(the
// film's path, as asked for) before its first frame, then draw(its RGBA
// pixels, width x height, rowBytes apart, seconds into it) on each
void MovieBackendSetOverlay(void (*begin)(const char *path),
                            void (*draw)(unsigned char *rgba, int width, int height, int rowBytes,
                                         double seconds));

// A film looping behind the Remastered menus: decoded on its own thread.
// LoopFrame: the newest frame's number; when it isn't lastSerial, copy() is
// given its pixels (RGBA, width x height). Its clock runs while it's asked.
void *MovieBackendLoopOpen(const char *path, int looping);
int MovieBackendLoopFrame(void *handle, int lastSerial,
                          void (*copy)(void *context, const void *rgba, int width, int height),
                          void *context);
void MovieBackendLoopClose(void *handle);
