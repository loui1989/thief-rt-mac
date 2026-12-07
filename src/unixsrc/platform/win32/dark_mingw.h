#pragma once
// MinGW (the Windows build of the SDL engine): the POSIX calls the engine
// makes that MinGW's C library lacks, implemented in win_posix.c. Included
// first by legacy_compat.h, so MinGW's own declarations of names that header
// then maps (_stricmp, itoa, _isnan, ...) are already behind us.
#ifdef __MINGW32__
#include <io.h>
#include <direct.h>
#include <float.h>
#include <malloc.h>
#include <process.h>
#include <math.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif
int dark_setenv(const char *name, const char *value, int overwrite);
int dark_unsetenv(const char *name);
char *dark_strcasestr(const char *haystack, const char *needle);
int dark_mkdir(const char *path);
char *dark_realpath(const char *path, char *resolved);
#ifdef __cplusplus
}
#endif

#define setenv dark_setenv
#define unsetenv dark_unsetenv
#define strcasestr dark_strcasestr
// POSIX's two-argument mkdir; Windows' takes the path alone
#define DARK_MKDIR_PICK(_1, _2, NAME, ...) NAME
#define DARK_MKDIR1(p) dark_mkdir(p)
#define DARK_MKDIR2(p, m) dark_mkdir(p)
#define mkdir(...) DARK_MKDIR_PICK(__VA_ARGS__, DARK_MKDIR2, DARK_MKDIR1, )(__VA_ARGS__)
#define realpath dark_realpath
#define malloc_usable_size _msize
#define malloc_trim(pad) _heapmin()
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef PATH_MAX
#define PATH_MAX 260
#endif
#endif
