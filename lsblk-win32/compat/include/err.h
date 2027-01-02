#ifndef UL_COMPAT_ERR_H
#define UL_COMPAT_ERR_H
/*BSD err.h поверх нативного strerror (без glibc-расширения %m) */
void ul_w32_errmsg(int doexit, int excode, int adderr, const char *fmt, ...);
#define err(eval, ...)   ul_w32_errmsg(1, (eval), 1, __VA_ARGS__)
#define errx(eval, ...)  ul_w32_errmsg(1, (eval), 0, __VA_ARGS__)
#define warn(...)        ul_w32_errmsg(0, 0, 1, __VA_ARGS__)
#define warnx(...)       ul_w32_errmsg(0, 0, 0, __VA_ARGS__)
#endif
