// POSIX calls the engine makes that MinGW's C library doesn't have, on
// Windows' own (unixsrc/platform/win32/*.h declare them). Built without the
// engine's byte packing, so <windows.h> is safe here.
#include <windows.h>
#include <ctype.h>
#include <direct.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

int dark_setenv(const char *name, const char *value, int overwrite)
{
   if (!name || !*name || strchr(name, '=')) {
      errno = EINVAL;
      return -1;
   }
   if (!overwrite && getenv(name))
      return 0;
   return _putenv_s(name, value ? value : "") == 0 ? 0 : -1;
}

int dark_unsetenv(const char *name)
{
   if (!name || !*name || strchr(name, '=')) {
      errno = EINVAL;
      return -1;
   }
   return _putenv_s(name, "") == 0 ? 0 : -1;
}

char *dark_strcasestr(const char *haystack, const char *needle)
{
   const size_t n = strlen(needle);
   if (!n)
      return (char *)haystack;
   for (; *haystack; ++haystack)
      if (_strnicmp(haystack, needle, n) == 0)
         return (char *)haystack;
   return NULL;
}

int dark_mkdir(const char *path)
{
   return _mkdir(path);
}

char *dark_realpath(const char *path, char *resolved)
{
   char *out = resolved ? resolved : (char *)malloc(MAX_PATH);
   if (!out)
      return NULL;
   const DWORD n = GetFullPathNameA(path, MAX_PATH, out, NULL);
   if (n == 0 || n >= MAX_PATH || GetFileAttributesA(out) == INVALID_FILE_ATTRIBUTES) {
      if (!resolved)
         free(out);
      errno = ENOENT;
      return NULL;
   }
   return out;
}

// fnmatch: '*', '?', '[...]' (with '!' or '^' and ranges), '\\' escapes
static int fold(int c, int flags) { return (flags & 0x10) ? tolower((unsigned char)c) : (unsigned char)c; }

static int match(const char *p, const char *s, int flags)
{
   for (;; ++p, ++s) {
      switch (*p) {
      case '\0':
         return *s ? 1 : 0;
      case '?':
         if (!*s || ((flags & 0x02) && (*s == '/' || *s == '\\')))
            return 1;
         break;
      case '*':
         while (*p == '*')
            ++p;
         if (!*p)
            return (flags & 0x02) && (strchr(s, '/') || strchr(s, '\\')) ? 1 : 0;
         for (; *s; ++s) {
            if (match(p, s, flags) == 0)
               return 0;
            if ((flags & 0x02) && (*s == '/' || *s == '\\'))
               return 1;
         }
         return match(p, s, flags);
      case '[': {
         const char *q = p + 1;
         const int negate = *q == '!' || *q == '^';
         int found = 0;
         if (!*s)
            return 1;
         if (negate)
            ++q;
         do {
            int lo = (unsigned char)*q, hi;
            if (!lo)
               return 1;
            if (lo == '\\' && !(flags & 0x01) && q[1])
               lo = (unsigned char)*++q;
            hi = lo;
            if (q[1] == '-' && q[2] && q[2] != ']') {
               hi = (unsigned char)q[2];
               q += 2;
            }
            if (fold(*s, flags) >= fold(lo, flags) && fold(*s, flags) <= fold(hi, flags))
               found = 1;
            ++q;
         } while (*q != ']');
         if (found == negate)
            return 1;
         p = q;
         break;
      }
      case '\\':
         if (!(flags & 0x01) && p[1])
            ++p;
         /* fall through */
      default:
         if (fold(*p, flags) != fold(*s, flags))
            return 1;
         break;
      }
   }
}

int fnmatch(const char *pattern, const char *string, int flags)
{
   return match(pattern, string, flags);
}

#include <stdio.h>
#include <psapi.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>

int dark_win_sdl_window(SDL_Window *window, void **hinstance, void **hwnd)
{
   SDL_SysWMinfo info;
   SDL_VERSION(&info.version);
   if (!window || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WINDOWS)
      return 0;
   *hwnd = (void *)info.info.win.window;
   *hinstance = (void *)info.info.win.hinstance;
   if (!*hinstance)
      *hinstance = (void *)GetModuleHandleA(NULL);
   return *hwnd != NULL;
}

long long dark_win_free_bytes(const char *path)
{
   ULARGE_INTEGER avail;
   if (!GetDiskFreeSpaceExA(path && *path ? path : ".", &avail, NULL, NULL))
      return -1;
   return (long long)avail.QuadPart;
}

int dark_win_executable_path(char *path, size_t capacity)
{
   if (!path || capacity == 0)
      return 0;
   const DWORD n = GetModuleFileNameA(NULL, path, (DWORD)capacity);
   if (n == 0 || n >= capacity) {
      path[0] = '\0';
      return 0;
   }
   for (char *p = path; *p; ++p)
      if (*p == '\\')
         *p = '/';
   return 1;
}

int dark_win_memory(unsigned long long *total, unsigned long long *available)
{
   MEMORYSTATUSEX m;
   m.dwLength = sizeof(m);
   if (!GlobalMemoryStatusEx(&m))
      return 0;
   *total = m.ullTotalPhys;
   *available = m.ullAvailPhys;
   return 1;
}

// one argument, quoted the way CommandLineToArgvW reads it back
static void append_quoted(char *line, size_t cap, const char *arg)
{
   size_t n = strlen(line);
   if (n && n + 1 < cap)
      line[n++] = ' ';
   if (n + 1 < cap)
      line[n++] = '"';
   for (const char *p = arg; *p && n + 3 < cap; ++p) {
      size_t slashes = 0;
      while (*p == '\\') {
         ++slashes;
         ++p;
      }
      if (!*p || *p == '"') {
         // backslashes before a quote (or the closing one) are doubled
         for (size_t i = 0; i < slashes * 2 && n + 3 < cap; ++i)
            line[n++] = '\\';
         if (!*p)
            break;
         line[n++] = '\\';
         line[n++] = '"';
      } else {
         for (size_t i = 0; i < slashes && n + 3 < cap; ++i)
            line[n++] = '\\';
         line[n++] = *p;
      }
   }
   if (n + 1 < cap)
      line[n++] = '"';
   line[n] = '\0';
}

int dark_win_spawn_detached(char *const *argv, int argc)
{
   static char line[32768];
   line[0] = '\0';
   for (int i = 0; i < argc && argv[i]; ++i)
      append_quoted(line, sizeof(line), argv[i]);
   STARTUPINFOA si;
   PROCESS_INFORMATION pi;
   memset(&si, 0, sizeof(si));
   si.cb = sizeof(si);
   if (!CreateProcessA(argv[0], line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
      return 0;
   CloseHandle(pi.hThread);
   CloseHandle(pi.hProcess);
   return 1;
}

int dark_win_capture_window(void *hwnd, const char *path)
{
   HWND w = (HWND)hwnd;
   RECT r;
   POINT origin = {0, 0};
   if (!w || !GetClientRect(w, &r) || !ClientToScreen(w, &origin))
      return 0;
   const int width = r.right - r.left, height = r.bottom - r.top;
   if (width <= 0 || height <= 0)
      return 0;
   HDC screen = GetDC(NULL);
   HDC mem = CreateCompatibleDC(screen);
   HBITMAP bmp = CreateCompatibleBitmap(screen, width, height);
   HGDIOBJ old = SelectObject(mem, bmp);
   // From the screen (a Vulkan window's frames reach only that: PrintWindow
   // gave a long stale one), with the window brought above the rest first --
   // a test run's, on a desktop someone may be using
   SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
   Sleep(150);
   BitBlt(mem, 0, 0, width, height, screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
   SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
   SelectObject(mem, old);
   BITMAPINFOHEADER bi;
   memset(&bi, 0, sizeof(bi));
   bi.biSize = sizeof(bi);
   bi.biWidth = width;
   bi.biHeight = height;
   bi.biPlanes = 1;
   bi.biBitCount = 24;
   bi.biCompression = BI_RGB;
   const DWORD stride = ((DWORD)width * 3 + 3) & ~3u;
   bi.biSizeImage = stride * (DWORD)height;
   unsigned char *pixels = (unsigned char *)malloc(bi.biSizeImage);
   int ok = 0;
   if (pixels && GetDIBits(mem, bmp, 0, (UINT)height, pixels, (BITMAPINFO *)&bi, DIB_RGB_COLORS)) {
      FILE *f = fopen(path, "wb");
      if (f) {
         BITMAPFILEHEADER fh;
         memset(&fh, 0, sizeof(fh));
         fh.bfType = 0x4D42;
         fh.bfOffBits = sizeof(fh) + sizeof(bi);
         fh.bfSize = fh.bfOffBits + bi.biSizeImage;
         ok = fwrite(&fh, sizeof(fh), 1, f) == 1 && fwrite(&bi, sizeof(bi), 1, f) == 1 &&
              fwrite(pixels, bi.biSizeImage, 1, f) == 1;
         fclose(f);
      }
   }
   free(pixels);
   DeleteObject(bmp);
   DeleteDC(mem);
   ReleaseDC(NULL, screen);
   return ok;
}

int backtrace(void **buffer, int size)
{
   return size > 0 ? (int)RtlCaptureStackBackTrace(1, (DWORD)size, buffer, NULL) : 0;
}

char **backtrace_symbols(void *const *buffer, int size)
{
   // one block: the pointers, then "module+0xoffset" texts
   const size_t each = MAX_PATH + 32;
   char **out = (char **)malloc((size_t)size * (sizeof(char *) + each));
   if (!out)
      return NULL;
   char *text = (char *)(out + size);
   for (int i = 0; i < size; ++i, text += each) {
      out[i] = text;
      HMODULE module = NULL;
      char name[MAX_PATH] = "?";
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCSTR)buffer[i], &module) && module) {
         GetModuleFileNameA(module, name, sizeof(name));
         const char *base = strrchr(name, '\\');
         snprintf(text, each, "%s+0x%llx", base ? base + 1 : name,
                  (unsigned long long)((const char *)buffer[i] - (const char *)module));
      } else {
         snprintf(text, each, "%p", buffer[i]);
      }
   }
   return out;
}

void dark_win_dpi_aware(void)
{
   typedef BOOL(WINAPI * SetCtx)(HANDLE);
   HMODULE user32 = GetModuleHandleA("user32.dll");
   SetCtx set = user32 ? (SetCtx)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 is (HANDLE)-4
   if (!set || !set((HANDLE)(INT_PTR)-4))
      SetProcessDPIAware();
}

void dark_win_terminate(void)
{
   TerminateProcess(GetCurrentProcess(), 0);
}
