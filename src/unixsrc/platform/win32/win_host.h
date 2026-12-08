#pragma once
// MinGW: Windows calls the SDL engine needs, kept behind plain C declarations
// so engine code never includes <windows.h> (win_posix.c implements them).
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// the running executable's full path, with '/' separators
int dark_win_executable_path(char *path, size_t capacity);
// physical memory, in bytes
int dark_win_memory(unsigned long long *total, unsigned long long *available);
// starts argv[0] with the given arguments, not waiting for it
int dark_win_spawn_detached(char *const *argv, int argc);
// a window's client area as it is on screen, written as a 24-bit BMP
int dark_win_capture_window(void *hwnd, const char *path);
// an SDL window's HINSTANCE and HWND (for a Vulkan surface)
struct SDL_Window;
int dark_win_sdl_window(struct SDL_Window *window, void **hinstance, void **hwnd);
// the process sees the screen's real pixels (per-monitor DPI aware)
void dark_win_dpi_aware(void);
// free bytes on the drive holding path, or -1
long long dark_win_free_bytes(const char *path);
// end the process at once (no DLL's detach)
void dark_win_terminate(void);
#ifdef __cplusplus
}
#endif
