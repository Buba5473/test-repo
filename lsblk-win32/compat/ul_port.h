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
/* ---- MinGW-w64 CRT gaps used by upstream lib/strutils.c ----
 * suseconds_t and the setuid/setgid/sticky mode bits are POSIX-only;
 * UCRT/MinGW headers omit them. Values match glibc so xstrmode() and
 * strtotimeval_or_err() compile unmodified (zero-patch policy). */
#ifndef UL_HAVE_SUSECONDS_T
#define UL_HAVE_SUSECONDS_T 1
typedef long suseconds_t;   /* same width as struct timeval::tv_usec */
#endif
#ifndef S_ISUID
#define S_ISUID 0004000
#endif
#ifndef S_ISGID
#define S_ISGID 0002000
#endif
#ifndef S_ISVTX
#define S_ISVTX 0001000
#endif
/* POSIX mode tests missing from MinGW sys/stat.h: without them upstream
 * xstrmode() compiles as implicit calls and dies at link time. */
#ifndef S_IFLNK
#define S_IFLNK 0120000
#endif
#ifndef S_IFSOCK
#define S_IFSOCK 0140000
#endif
#ifndef S_ISLNK
#define S_ISLNK(m)  (((m) & S_IFMT) == S_IFLNK)
#endif
#ifndef S_ISSOCK
#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)
#endif

/* upstream c.h при HAVE_PROGRAM_INVOCATION_SHORT_NAME ждёт глобальную переменную */
extern char *program_invocation_short_name;

#ifndef HAVE_ASPRINTF
int asprintf(char **strp, const char *fmt, ...);
#endif
#ifndef HAVE_VASPRINTF
int vasprintf(char **strp, const char *fmt, va_list ap);
#endif
#ifndef HAVE_FMEMOPEN
FILE *fmemopen(void *buf, size_t size, const char *mode);   /* tmpfile-based, win32_port.c */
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
#include <stdlib.h>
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

/* API-EXT: only _SC_HOST_NAME_MAX is needed by upstream inline code. */
static inline long sysconf(int name)
{
    if (name == _SC_HOST_NAME_MAX) return 255;
    errno = EINVAL;
    return -1;
}
extern int ul_w32_is_elevated(void);   /* compat/win32_port.c */
/* POSIX ids do not exist on Windows; map elevation to root/nobody so
 * upstream "am I root" checks behave meaningfully. */
static inline uid_t getuid(void)  { return ul_w32_is_elevated() ? 0 : 65534; }
static inline uid_t geteuid(void) { return ul_w32_is_elevated() ? 0 : 65534; }
static inline gid_t getgid(void)  { return ul_w32_is_elevated() ? 0 : 65534; }
static inline gid_t getegid(void) { return ul_w32_is_elevated() ? 0 : 65534; }
/* API-EXT: privilege switching is not applicable on Windows; fail-safe. */
static inline int setuid(uid_t u) { (void)u; errno = ENOSYS; return -1; }
static inline int setgid(gid_t g) { (void)g; errno = ENOSYS; return -1; }

static inline int dprintf(int fd, const char *fmt, ...)
{
	char buf[1024]; char *dyn = NULL; va_list ap; int n, rc;
	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n < 0) return -1;
	if ((size_t)n >= sizeof(buf)) {
		dyn = (char *) malloc((size_t)n + 1);
		if (!dyn) return -1;
		va_start(ap, fmt);
		n = vsnprintf(dyn, (size_t)n + 1, fmt, ap);
		va_end(ap);
		if (n < 0) { free(dyn); return -1; }
	}
	rc = _write(fd, dyn ? dyn : buf, (unsigned int)n);
	free(dyn);
	return rc;
}
#endif /* UL_POSIX_STUBS */

#endif /* UL_WIN32_PORT_H */
