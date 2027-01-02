#ifndef UL_BLKID_PORT_H
#define UL_BLKID_PORT_H
/* API-EXT / EXPERIMENTAL (patch v4).
 *
 * Applied ONLY to libblkid translation units when -DWITH_BLKID=ON. The native
 * lsblk/backend code keeps the light compat/ul_port.h and is never affected.
 *
 * System headers are included BEFORE the macro aliases, so the POSIX
 * prototypes are parsed unmodified. (The original design document defined the
 * macros first and globally, which rewrote the CRT declarations and broke
 * ordinary file I/O -- that mistake is deliberately not repeated here.)
 */
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include "posix_blk_fd.h"

/* Linux ioctl numbers libblkid/lib/blkdev.c may ask for. Unknown requests are
 * answered with ENOTTY by ul_blk_ioctl(), never with invented data. */
#define BLKROGET         0x125E
#define BLKRRPART        0x125F
#define BLKGETSIZE       UL_BLKGETSIZE
#define BLKSSZGET        UL_BLKSSZGET
#define BLKSECTGET       0x1267
#define BLKGETSIZE64     UL_BLKGETSIZE64
#define BLKIOMIN         UL_BLKIOMIN
#define BLKIOOPT         0x1279
#define BLKALIGNOFF      0x127A
#define BLKPBSZGET       0x127B
#define BLKDISCARDZEROES 0x127C
#define BLKROTATIONAL    0x127E
#define BLKGETZONESZ     0x1284
#define BLKGETNRZONES    0x1285

#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/* Scoped aliases: block paths get virtual descriptors, everything else falls
 * through to the CRT inside ul_blk_*. */
#define open(p, ...)    ul_blk_open((p), 0)
#define close(fd)       ul_blk_close(fd)
#define read(fd, b, n)  ul_blk_read((fd), (b), (n))
#define lseek(fd, o, w) ul_blk_lseek((fd), (o), (w))
#define fstat(fd, st)   ul_blk_fstat((fd), (st))
#define stat(p, st)     ul_blk_stat((p), (st))
#define ioctl(fd, r, a) ul_blk_ioctl((fd), (r), (a))
#endif /* UL_BLKID_PORT_H */
