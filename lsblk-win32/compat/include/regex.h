#ifndef UL_COMPAT_REGEX_H
#define UL_COMPAT_REGEX_H
/* POSIX regex для libsmartcols filter-param.c -> статический PCRE2 */
#define PCRE2_STATIC 1
#include <pcre2posix.h>
#endif
