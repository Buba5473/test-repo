#ifndef UL_COMPAT_REGEX_H
#define UL_COMPAT_REGEX_H
/* Live compat header: libsmartcols filter-param.c includes <regex.h> -> PCRE2 POSIX. */
#define PCRE2_STATIC 1
#include <pcre2posix.h>
#endif
