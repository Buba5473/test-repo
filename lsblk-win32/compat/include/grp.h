#ifndef UL_COMPAT_GRP_H
#define UL_COMPAT_GRP_H
/* include/c.h безусловно включает <grp.h>; функций группы нам не нужно. */
#include <sys/types.h>
#ifndef UL_HAVE_GID_T
typedef unsigned int gid_t;
#endif
/* API-EXT: live compat header (c.h includes <grp.h>); group DB unused by lsblk. */
struct group { char *gr_name; char *gr_passwd; gid_t gr_gid; char **gr_mem; };
#endif
