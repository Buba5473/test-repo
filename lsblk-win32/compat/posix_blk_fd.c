/* API-EXT (patch v4) -- see compat/include/posix_blk_fd.h.
 * Not compiled in the default build (added by -DWITH_BLKID=ON only).
 * Non-device paths fall through to the CRT, so this layer is transparent for
 * regular files; only \\.\, //./ and \\?\ paths get a virtual descriptor.
 */
#include "posix_blk_fd.h"
#include "w32_lsblk.h"
#include <winioctl.h>
#include <io.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
	HANDLE   h;
	uint64_t pos, size;
	uint32_t sec;
	int      used;
} ul_blk_fd_t;

static ul_blk_fd_t g_fds[UL_BLK_FD_MAX];

static ul_blk_fd_t *slot(int fd)
{
	int i = fd - UL_BLK_FD_BASE;
	if (i < 0 || i >= UL_BLK_FD_MAX || !g_fds[i].used) return NULL;
	return &g_fds[i];
}
int ul_blk_is_fd(int fd) { return slot(fd) != NULL; }
uint64_t ul_blk_size(int fd)
{ ul_blk_fd_t *b = slot(fd); return b ? b->size : 0; }
uint32_t ul_blk_sector_size(int fd)
{ ul_blk_fd_t *b = slot(fd); return b ? b->sec : 512; }

int ul_blk_is_device_path(const char *p)
{
	if (!p) return 0;
	return !strncmp(p, "\\\\.\\", 4) || !strncmp(p, "//./", 4) ||
	       !strncmp(p, "\\\\?\\", 4);
}
static int err_from_win(DWORD e)
{
	switch (e) {
	case ERROR_ACCESS_DENIED:     return EACCES;
	case ERROR_FILE_NOT_FOUND:
	case ERROR_PATH_NOT_FOUND:    return ENOENT;
	case ERROR_SHARING_VIOLATION: return EBUSY;
	case ERROR_INVALID_PARAMETER: return EINVAL;
	default:                      return EIO;
	}
}
int ul_blk_open(const char *path, int flags)
{
	wchar_t w[1024];
	ul_blk_fd_t *b = NULL;
	HANDLE h;
	DISK_GEOMETRY_EX dg;
	GET_LENGTH_INFORMATION li;
	DWORD got = 0;
	int i;
	if (!ul_blk_is_device_path(path)) return _open(path, flags | _O_BINARY, 0666);
	for (i = 0; i < UL_BLK_FD_MAX; i++)
		if (!g_fds[i].used) { b = &g_fds[i]; break; }
	if (!b) { errno = EMFILE; return -1; }
	if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, (int) ARRAYSIZE(w))) {
		errno = EINVAL; return -1;
	}
	h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
			NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE) { errno = err_from_win(GetLastError()); return -1; }
	memset(b, 0, sizeof(*b));
	b->h = h; b->sec = 512; b->used = 1;
	if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0,
			    &dg, sizeof(dg), &got, NULL)) {
		b->size = (uint64_t) dg.DiskSize.QuadPart;
		if (dg.Geometry.BytesPerSector) b->sec = dg.Geometry.BytesPerSector;
	} else if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
				   &li, sizeof(li), &got, NULL)) {
		b->size = (uint64_t) li.Length.QuadPart;
	}
	return UL_BLK_FD_BASE + (int) (b - g_fds);
}
int ul_blk_close(int fd)
{
	ul_blk_fd_t *b = slot(fd);
	if (!b) return _close(fd);
	CloseHandle(b->h);
	memset(b, 0, sizeof(*b));
	return 0;
}
long long ul_blk_lseek(int fd, long long off, int whence)
{
	ul_blk_fd_t *b = slot(fd);
	long long np;
	if (!b) return _lseeki64(fd, off, whence);
	switch (whence) {
	case SEEK_SET: np = off; break;
	case SEEK_CUR: np = (long long) b->pos + off; break;
	case SEEK_END: np = (long long) b->size + off; break;
	default: errno = EINVAL; return -1;
	}
	if (np < 0) { errno = EINVAL; return -1; }
	b->pos = (uint64_t) np;
	return np;
}
int ul_blk_read(int fd, void *buf, size_t n)
{
	ul_blk_fd_t *b = slot(fd);
	if (!b) return _read(fd, buf, (unsigned int) n);
	if (!n) return 0;
	if (b->size && b->pos >= b->size) return 0;
	if (b->size && n > (size_t) (b->size - b->pos))
		n = (size_t) (b->size - b->pos);   /* clamp to the device end */
	if (!w32_read_at(b->h, b->pos, buf, n, b->sec)) { errno = EIO; return -1; }
	b->pos += n;
	return (int) n;
}
static int copy_stat(struct stat *st, const struct _stat64 *s)
{
	memset(st, 0, sizeof(*st));
	st->st_mode  = s->st_mode;
	st->st_size  = (off_t) s->st_size;
	st->st_dev   = s->st_dev;
	st->st_rdev  = s->st_rdev;
	st->st_nlink = s->st_nlink;
	st->st_mtime = (time_t) s->st_mtime;
	return 0;
}
int ul_blk_fstat(int fd, struct stat *st)
{
	ul_blk_fd_t *b = slot(fd);
	struct _stat64 s;
	if (!b) {
		if (_fstat64(fd, &s) != 0) return -1;
		return copy_stat(st, &s);
	}
	if (!st) { errno = EINVAL; return -1; }
	memset(st, 0, sizeof(*st));
	st->st_mode  = S_IFBLK | 0600;
	st->st_nlink = 1;
	st->st_size  = (off_t) b->size;
	st->st_dev = st->st_rdev = 1;
	return 0;
}
int ul_blk_stat(const char *path, struct stat *st)
{
	struct _stat64 s;
	int fd, rc;
	if (!ul_blk_is_device_path(path)) {
		if (_stat64(path, &s) != 0) return -1;
		return copy_stat(st, &s);
	}
	fd = ul_blk_open(path, O_RDONLY);
	if (fd < 0) return -1;
	rc = ul_blk_fstat(fd, st);
	ul_blk_close(fd);
	return rc;
}
/* Only facts we actually know are answered; everything else is ENOTTY so that
 * callers leave the property unknown instead of printing a fabricated value. */
int ul_blk_ioctl(int fd, unsigned long req, void *arg)
{
	ul_blk_fd_t *b = slot(fd);
	if (!b || !arg) { errno = ENOTTY; return -1; }
	if (req == UL_BLKGETSIZE64) { *(uint64_t *) arg = b->size; return 0; }
	if (req == UL_BLKGETSIZE)   { *(unsigned long *) arg = (unsigned long) (b->size / 512); return 0; }
	if (req == UL_BLKSSZGET)    { *(int *) arg = (int) b->sec; return 0; }
	if (req == UL_BLKIOMIN)     { *(int *) arg = (int) b->sec; return 0; }
	errno = ENOTTY;
	return -1;
}
