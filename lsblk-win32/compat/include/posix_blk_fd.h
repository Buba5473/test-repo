#ifndef UL_POSIX_BLK_FD_H
#define UL_POSIX_BLK_FD_H
/* API-EXT (patch v4): virtual POSIX file descriptors for Windows block devices.
 *
 * Revives the block-FD layer of the original design document, but WITHOUT the
 * global open/read/close macros: callers use the explicit ul_blk_* API. Macro
 * aliases live in compat/blkid_port.h and are applied ONLY to libblkid TUs
 * (-DWITH_BLKID=ON), never to the native lsblk/backend code.
 *
 * NOT part of the default build. Intended future consumers: libblkid, wipefs,
 * fdisk -l. Sector-aligned I/O is deliberately NOT duplicated here: it reuses
 * w32_read_at() from src/w32_probe.c.
 */
#include <stdint.h>
#include <stddef.h>
#include <sys/stat.h>

#ifndef S_IFBLK
#define S_IFBLK 0060000
#endif
#ifndef S_ISBLK
#define S_ISBLK(m) (((m) & S_IFMT) == S_IFBLK)
#endif

#define UL_BLK_FD_BASE 10000
#define UL_BLK_FD_MAX  64

/* Linux block ioctl numbers (only the ones we can answer truthfully). */
#define UL_BLKGETSIZE64 0x80081272ULL
#define UL_BLKGETSIZE   0x1260UL
#define UL_BLKSSZGET    0x1268UL
#define UL_BLKIOMIN     0x1278UL

int       ul_blk_is_device_path(const char *path);
int       ul_blk_is_fd(int fd);
int       ul_blk_open(const char *path, int flags);
int       ul_blk_close(int fd);
long long ul_blk_lseek(int fd, long long off, int whence);
int       ul_blk_read(int fd, void *buf, size_t n);
int       ul_blk_fstat(int fd, struct stat *st);
int       ul_blk_stat(const char *path, struct stat *st);
int       ul_blk_ioctl(int fd, unsigned long req, void *arg);
uint64_t  ul_blk_size(int fd);
uint32_t  ul_blk_sector_size(int fd);
#endif /* UL_POSIX_BLK_FD_H */
