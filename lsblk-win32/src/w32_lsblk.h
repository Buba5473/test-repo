#ifndef W32_LSBLK_H
#define W32_LSBLK_H

#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#define W32_DISK 1
#define W32_PART 2
#define W32_VOL  3

typedef struct w32_dev {
    int      kind;
    uint32_t disknum, partnum;
    uint64_t pstart, plen;               /* геометрия раздела на диске */

    char name[160], path[300], type[16], tran[16];
    char vendor[64], model[128], serial[128], rev[32], hctl[32], wwn[80];
    char fstype[48], fsver[16], label[160], uuid[80];
    char pttype[8], ptuuid[64], parttype[80], parttypename[96];
    char partlabel[160], partuuid[64];
    char owner[64], group[64], mode[16];
    HANDLE h;   /* cached disk handle (fallback probes) */
    char mountpoints[2048], fsroots[1024], state[16], sched[16];

    uint64_t size, start, fssize, fsavail, fsused, partflags;
    uint32_t logsec, physec, minio, optio, discgran, discmax, discaln, ra, rqsize;
    uint32_t maj, min;
    int      partn, fsuse;              /* fsuse: %, -1 = неизвестно */
    int      rota, rm, ro, hotplug, disczero, wsame, zoned, mq, dax, rnd;
    int      read_ok;                   /* доступно чтение сырых секторов */

    struct w32_dev **parent, **child;
    size_t nparent, nchild;
    int matched, onpath, printed;
} w32_dev_t;

typedef struct { w32_dev_t **v; size_t n, cap; } w32_list_t;

void w32_link(w32_dev_t *parent, w32_dev_t *child);
int  w32_scan(w32_list_t *out, int use_wmi);
void w32_list_free(w32_list_t *l);

int  w32_read_at(HANDLE h, uint64_t pos, void *buf, size_t n, uint32_t sec);
void w32_probe_fs(HANDLE h, uint64_t off, uint64_t len, uint32_t sec,
                  char *fs, size_t fssz, char *ver, size_t versz,
                  char *label, size_t lblsz, char *uuid, size_t uuidsz);

void w32_probe_cleanup(void);
int  ul_w32_is_elevated(void);
char **w32_utf8_argv(int *argc);
#ifdef WITH_BLKID
/* API-EXT: optional libblkid second stage (src/w32_blkid.c). */
void w32_blkid_probe(const char *path, uint64_t off, uint64_t size,
		     char *fs, size_t fssz, char *ver, size_t versz,
		     char *label, size_t lblsz, char *uuid, size_t uuidsz);
#endif
void w32_console_init(void);
void w32_progname(const char *argv0);

#endif
