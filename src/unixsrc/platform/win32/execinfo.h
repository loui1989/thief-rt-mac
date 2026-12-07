#pragma once
// MinGW: glibc's backtrace calls, on RtlCaptureStackBackTrace (win_posix.c)
#ifdef __cplusplus
extern "C" {
#endif
int backtrace(void **buffer, int size);
char **backtrace_symbols(void *const *buffer, int size);
#ifdef __cplusplus
}
#endif
