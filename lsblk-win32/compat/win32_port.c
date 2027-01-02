/* Нативные реализации того, что upstream берёт из POSIX:
   ошибки, имя программы, консоль UTF-8/VT, размер терминала, цвета, nl_langinfo. */
#include <windows.h>
#include <shellapi.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <locale.h>
#include <time.h>

#include "c.h"
#include "nls.h"
#include "colors.h"
#include "ttyutils.h"
#include "w32_lsblk.h"
#include "w32_trace.h"

char *program_invocation_short_name = (char *) "lsblk";

/* ---- трассировка debug-сборки (LSBLK_DEBUG) ---- */
int w32_boot_on = 0;
void w32_boot_impl(const char *stage)
{
    char buf[96]; DWORD n = 0; int k = 0;
    if (!w32_boot_on) return;
    buf[k++] = '[';
    for (const char *p = "boot"; *p && k < 60; p++) buf[k++] = *p;
    buf[k++] = ']'; buf[k++] = ' ';
    for (const char *p = stage; *p && k < 90; p++) buf[k++] = *p;
    buf[k++] = '\n';
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), buf, (DWORD) k, &n, NULL);
}
/* Runs before main(): kill invisible system dialogs (media-not-ready boxes)
 * and hidden WER popups so a crash surfaces as an exit code, not silence. */
__attribute__((constructor)) static void w32_early_init(void)
{
    const char *e = getenv("LSBLK_BOOT");
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (e && *e && strcmp(e, "0")) w32_boot_on = 1;
    w32_boot_impl("ctor");
}
int w32_trace_on = 0;

void w32_trace_impl(const char *tag, const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "lsblk[%s]: ", tag);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void w32_trace_init(void)
{
    const char *e = getenv("LSBLK_DEBUG");
    char buf[128]; char *sv = NULL, *tk;
    if (!e || !*e) return;
    if (!strcmp(e, "all")) { w32_trace_on = 0xffff; return; }
    snprintf(buf, sizeof(buf), "%s", e);
    for (tk = strtok_s(buf, ",", &sv); tk; tk = strtok_s(NULL, ",", &sv)) {
        if (!strcmp(tk, "cli"))        w32_trace_on |= W32_TR_CLI;
        else if (!strcmp(tk, "scan"))  w32_trace_on |= W32_TR_SCAN;
        else if (!strcmp(tk, "vol"))   w32_trace_on |= W32_TR_VOL;
        else if (!strcmp(tk, "probe")) w32_trace_on |= W32_TR_PROBE;
        else if (!strcmp(tk, "wmi"))   w32_trace_on |= W32_TR_WMI;
        else w32_trace_on |= (int) strtoul(tk, NULL, 0);
    }
}

void w32_progname(const char *argv0)
{
    static char buf[256];
    const char *p1, *p2, *base;
    if (!argv0 || !*argv0) return;
    p1 = strrchr(argv0, '\\'); p2 = strrchr(argv0, '/');
    base = (p1 > p2 ? p1 : p2);
    snprintf(buf, sizeof(buf), "%s", base ? base + 1 : argv0);
    program_invocation_short_name = buf;
}

/* Elevation check: root-equivalent (uid 0) when running elevated.
 * Cached: the process token elevation cannot change during its lifetime. */
/* Elevation check (cached: process token elevation cannot change at runtime). */
int ul_w32_is_elevated(void)
{
    static int cached = -1;
    HANDLE tok = NULL; TOKEN_ELEVATION te; DWORD ret = 0;
    if (cached >= 0) return cached;
    cached = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &ret))
            cached = te.TokenIsElevated != 0;
        CloseHandle(tok);
    }
    return cached;
}
/* Full Unicode argv: CRT argv follows the process code page (ANSI before
 * Win10 1903); rebuild from the wide command line so non-ASCII args work. */
static char **g_u8argv; static int g_u8argc;
static void u8argv_free(void)
{
    int i;
    if (!g_u8argv) return;
    for (i = 0; i < g_u8argc; i++) free(g_u8argv[i]);
    free(g_u8argv); g_u8argv = NULL;
}
char **w32_utf8_argv(int *argc)
{
    int wn = 0, i;
    wchar_t **wv = CommandLineToArgvW(GetCommandLineW(), &wn);
    char **av;
    if (!wv || wn <= 0) return NULL;
    av = (char **) calloc((size_t) wn + 1, sizeof(char *));
    if (!av) { LocalFree(wv); return NULL; }
    for (i = 0; i < wn; i++) {
        int need = WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, NULL, 0, NULL, NULL);
        if (need <= 0) goto fail;
        av[i] = (char *) malloc((size_t) need);
        if (!av[i]) goto fail;
        WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, av[i], need, NULL, NULL);
    }
    LocalFree(wv);
    g_u8argv = av; g_u8argc = wn; *argc = wn;
    atexit(u8argv_free);
    return av;
fail:
    while (i--) free(av[i]);
    free(av); LocalFree(wv); return NULL;
}

void w32_console_init(void)
{
    w32_boot_impl("console_init");
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
        SetConsoleMode(h, mode | ENABLE_PROCESSED_OUTPUT |
                          ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    {   /* stderr too: warnings may be colorized later */
        HANDLE e = GetStdHandle(STD_ERROR_HANDLE); DWORD em = 0;
        if (e != INVALID_HANDLE_VALUE && GetConsoleMode(e, &em))
            SetConsoleMode(e, em | ENABLE_PROCESSED_OUTPUT |
                              ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    /* UTF-8 для mbrtowc/wcwidth; LC_NUMERIC остаётся "C" */
    setlocale(LC_CTYPE, ".UTF-8");
}

void ul_w32_errmsg(int doexit, int excode, int adderr, const char *fmt, ...)
{
    int errsv = errno;
    fprintf(stderr, "%s: ", program_invocation_short_name);
    if (fmt) {
        va_list ap; va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        if (adderr) fputs(": ", stderr);
    }
    if (adderr) fputs(strerror(errsv), stderr);
    fputc('\n', stderr);
    if (doexit) exit(excode);
}

/* ---------- nl_langinfo: консоль всегда UTF-8 ---------- */
char *langinfo_fallback(nl_item item)
{
    switch (item) {
    case CODESET:  return (char *) "UTF-8";
    case RADIXCHAR:return (char *) ".";
    case THOUSEP:  return (char *) "";
    case YESEXPR:  return (char *) "^[yY]";
    case NOEXPR:   return (char *) "^[nN]";
    default:       return (char *) "";
    }
}

/* ---------- размер консоли вместо ioctl(TIOCGWINSZ) ---------- */
int get_terminal_dimension(int *cols, int *lines)
{
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    const char *env = getenv("COLUMNS");

    if (cols) *cols = 0;
    if (lines) *lines = 0;

    if (h != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(h, &csbi)) {
        if (cols)  *cols  = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        if (lines) *lines = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
    }
    if (env && *env && cols) {
        int v = atoi(env);
        if (v > 0) *cols = v;
    }
    return (cols && *cols > 0) ? 0 : -1;
}

int get_terminal_width(int default_width)
{
    int cols = 0;
    if (get_terminal_dimension(&cols, NULL) == 0 && cols > 0)
        return cols;
    return default_width > 0 ? default_width : 80;
}

/* ---------- цвета (замена lib/colors.c без terminal-colors.d/procfs) ---------- */
static int ul_colormode = UL_COLORMODE_AUTO;
static int ul_colors_ok = 0;
static int ul_colors_tmp_off = 0;

int colormode_from_string(const char *s)
{
    if (!s || !*s || !strcmp(s, "auto")) return UL_COLORMODE_AUTO;
    if (!strcmp(s, "never"))  return UL_COLORMODE_NEVER;
    if (!strcmp(s, "always")) return UL_COLORMODE_ALWAYS;
    return -EINVAL;
}
int colormode_or_err(const char *s)
{
    int m = colormode_from_string(s);
    if (m < 0) errx(EXIT_FAILURE, "unsupported color mode: %s", s);
    return m;
}
int colors_init(int mode, const char *util_name)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD md = 0;
    int tty = _isatty(_fileno(stdout));
    const char *no_color = getenv("NO_COLOR");
    (void) util_name;

    ul_colormode = mode;
    ul_colors_ok = tty && !(no_color && *no_color) &&
                   (GetConsoleMode(h, &md) &&
                    SetConsoleMode(h, md | ENABLE_VIRTUAL_TERMINAL_PROCESSING));
    /* auto = только настоящая консоль (как isatty в upstream).
     * TERM-эвристика удалена: в mintty при 'lsblk > file' она писала ANSI в файл.
     * Нужны цвета в пайпе/эмуляторе — используйте --color=always. */
    return ul_colors_ok;
}
int colors_mode(void)   { return ul_colormode; }
int colors_wanted(void)
{
    if (ul_colors_tmp_off) return 0;
    switch (ul_colormode) {
    case UL_COLORMODE_ALWAYS: return 1;
    case UL_COLORMODE_NEVER:  return 0;
    default:                  return ul_colors_ok;
    }
}
void colors_off(void) { ul_colors_tmp_off = 1; }
void colors_on(void)  { ul_colors_tmp_off = 0; }

void color_fenable(const char *seq, FILE *f)
{ if (colors_wanted() && seq && *seq) fputs(seq, f); }
void color_fdisable(FILE *f)
{ if (colors_wanted()) fputs("\033[0m", f); }
const char *color_get_disable_sequence(void) { return "\033[0m"; }
const char *color_scheme_get_sequence(const char *name, const char *dflt)
{ (void) name; return dflt; }
void color_scheme_fenable(const char *name, const char *dflt, FILE *f)
{ color_fenable(color_scheme_get_sequence(name, dflt), f); }

/* ---------- fallback-и POSIX, только если проба их не нашла ---------- */
#ifndef HAVE_VASPRINTF
int vasprintf(char **strp, const char *fmt, va_list ap)
{
    va_list cp; int n; char *p;
    va_copy(cp, ap);
    n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) return -1;
    p = (char *) malloc((size_t) n + 1);
    if (!p) return -1;
    *strp = p;
    return vsnprintf(p, (size_t) n + 1, fmt, ap);
}
#endif
#ifndef HAVE_ASPRINTF
int asprintf(char **strp, const char *fmt, ...)
{
    va_list ap; int rc;
    va_start(ap, fmt); rc = vasprintf(strp, fmt, ap); va_end(ap);
    return rc;
}
#endif
#ifndef HAVE_STRTOK_R
char *strtok_r(char *s, const char *delim, char **save) { return strtok_s(s, delim, save); }
#endif
#ifndef HAVE_WCWIDTH
int wcwidth(wchar_t wc)
{
    uint32_t c = (uint32_t) wc;   /* wchar_t 16-bit на Windows */
    if (c == 0) return 0;
    if (c < 32 || (c >= 0x7f && c < 0xa0)) return -1;
    if ((c >= 0x0300 && c <= 0x036f) || (c >= 0x200b && c <= 0x200f)) return 0;
    if ((c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0xa4cf) ||
        (c >= 0xac00 && c <= 0xd7a3) || (c >= 0xf900 && c <= 0xfaff) ||
        (c >= 0xfe30 && c <= 0xfe6f) || (c >= 0xff00 && c <= 0xff60) ||
        (c >= 0xffe0 && c <= 0xffe6) || (c >= 0x20000 && c <= 0x3fffd)) return 2;
    return 1;
}
#endif
#ifndef HAVE_TIMEGM
time_t timegm(struct tm *tm) { return _mkgmtime(tm); }
#endif
#ifndef HAVE_LOCALTIME_R
struct tm *localtime_r(const time_t *t, struct tm *res)
{ return localtime_s(res, t) == 0 ? res : NULL; }
#endif
#ifndef HAVE_FMEMOPEN
/* POSIX fmemopen() over tmpfile(): the libsmartcols filter parser only needs
 * a read-only FILE* over a string; write/append modes degrade to an anonymous
 * temp file (no caller in the tree uses them). Auto-removed on fclose. */
FILE *fmemopen(void *buf, size_t size, const char *mode)
{
    FILE *f = tmpfile();
    if (!f) return NULL;
    if (size && (!mode || mode[0] != 'w')) {
        if (fwrite(buf, 1, size, f) != size) { fclose(f); return NULL; }
        rewind(f);
    }
    return f;
}
#endif

#ifndef HAVE_STRPTIME
/* API-EXT: partial strptime (numeric specifiers only); lsblk does not call it. */
char *strptime(const char *s, const char *fmt, struct tm *tm)
{
    for (; *fmt; fmt++) {
        if (*fmt != '%') { if (*s != *fmt) return NULL; s++; continue; }
        fmt++;
        char *end = NULL; long v = strtol(s, &end, 10);
        if (end == s && *fmt != '%') return NULL;
        switch (*fmt) {
        case 'Y': tm->tm_year = (int) v - 1900; s = end; break;
        case 'm': tm->tm_mon  = (int) v - 1;    s = end; break;
        case 'd': tm->tm_mday = (int) v;        s = end; break;
        case 'H': tm->tm_hour = (int) v;        s = end; break;
        case 'M': tm->tm_min  = (int) v;        s = end; break;
        case 'S': tm->tm_sec  = (int) v;        s = end; break;
        case 'j': tm->tm_yday = (int) v - 1;    s = end; break;
        case '%': if (*s != '%') return NULL; s++; break;
        default:  return NULL;
        }
    }
    return (char *) s;
}
#endif
