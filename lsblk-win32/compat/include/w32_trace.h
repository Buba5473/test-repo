#ifndef W32_TRACE_H
#define W32_TRACE_H
/* Нативная трассировка debug-сборки lsblk-win32.
 * Release: TR() — мёртвый код if (0): аргументы проверяются -Wformat,
 * но в бинарник не попадают (DCE + --gc-sections убирают и реализацию).
 * Debug (UL_W32_TRACE): runtime-гейт по env LSBLK_DEBUG:
 *   LSBLK_DEBUG=all | cli,scan,vol,probe,wmi | <числовая маска>
 * Отладка upstream-таблиц отдельно: LIBSMARTCOLS_DEBUG=all (любая сборка). */
#include <stdio.h>

enum {
    W32_TR_CLI   = 1 << 0,
    W32_TR_SCAN  = 1 << 1,
    W32_TR_VOL   = 1 << 2,
    W32_TR_PROBE = 1 << 3,
    W32_TR_WMI   = 1 << 4
};

extern int w32_trace_on;
void w32_trace_impl(const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void w32_trace_init(void);
/* Boot breadcrumbs: raw WriteFile to STDERR, independent of CRT stdio/VT.
 * Enabled by LSBLK_BOOT=1 in ANY build (the guard lives inside the function);
 * used to localize silent early exits before the first normal output. */
void w32_boot_impl(const char *stage);
extern int w32_boot_on;

#ifdef UL_W32_TRACE
# define TR(cat, ...) do { if (w32_trace_on & W32_TR_##cat) \
        w32_trace_impl(#cat, __VA_ARGS__); } while (0)
# define TRACE_INIT() w32_trace_init()
#else
# define TR(cat, ...) do { if (0) w32_trace_impl(#cat, __VA_ARGS__); } while (0)
# define TRACE_INIT() ((void)0)
#endif
#endif /* W32_TRACE_H */
