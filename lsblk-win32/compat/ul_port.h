/* Лёгкий forced-include: НЕ тянет windows.h в upstream-единицы трансляции
   и НЕ подменяет open/stat/read макросами. Только реальные пробелы POSIX. */
#ifndef UL_WIN32_PORT_H
#define UL_WIN32_PORT_H

#include "config.h"
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>
#include <time.h>
#include <sys/time.h>      /* struct timeval, gettimeofday (MinGW-w64) */

/* upstream c.h при HAVE_PROGRAM_INVOCATION_SHORT_NAME ждёт глобальную переменную */
extern char *program_invocation_short_name;

#ifndef HAVE_ASPRINTF
int asprintf(char **strp, const char *fmt, ...);
#endif
#ifndef HAVE_VASPRINTF
int vasprintf(char **strp, const char *fmt, va_list ap);
#endif
#ifndef HAVE_STRTOK_R
char *strtok_r(char *s, const char *delim, char **save);
#endif
#ifndef HAVE_WCWIDTH
int wcwidth(wchar_t wc);
#endif
#ifndef HAVE_STRPTIME
char *strptime(const char *s, const char *fmt, struct tm *tm);
#endif
#ifndef HAVE_TIMEGM
time_t timegm(struct tm *tm);
#endif
#ifndef HAVE_LOCALTIME_R
struct tm *localtime_r(const time_t *t, struct tm *res);
#endif

/* ---- POSIX-хелперы, на которые ссылается inline-код upstream c.h ----
 * lsblk их НЕ вызывает; заглушки нужны, чтобы заголовки util-linux
 * компилировались на MinGW без патчинга upstream. ids=0 (в Windows нет
 * POSIX ids); setuid/setgid -> -1/ENOSYS (fail-safe, не фейковый успех);
 * sysconf/dprintf — минимальные нативные реализации. */
#ifndef UL_POSIX_STUBS
#define UL_POSIX_STUBS
#include <stdint.h>
#include <errno.h>
#include <io.h>
#include <stdarg.h>

#ifndef UL_HAVE_UID_T
#define UL_HAVE_UID_T 1
typedef unsigned int uid_t;
#endif
#ifndef UL_HAVE_GID_T
#define UL_HAVE_GID_T 1
typedef unsigned int gid_t;
#endif

#define _SC_HOST_NAME_MAX 180

static inline long sysconf(int name)
{
    if (name == _SC_HOST_NAME_MAX) return 255;
    errno = EINVAL;
    return -1;
}
static inline uid_t getuid(void)  { return 0; }
static inline uid_t geteuid(void) { return 0; }
static inline gid_t getgid(void)  { return 0; }
static inline gid_t getegid(void) { return 0; }
static inline int setuid(uid_t u) { (void)u; errno = ENOSYS; return -1; }
static inline int setgid(gid_t g) { (void)g; errno = ENOSYS; return -1; }

static inline int dprintf(int fd, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    return _write(fd, buf, (unsigned int)n);
}
#endif /* UL_POSIX_STUBS */

#endif /* UL_WIN32_PORT_H */
