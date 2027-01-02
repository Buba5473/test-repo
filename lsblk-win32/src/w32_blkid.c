/* API-EXT / EXPERIMENTAL (patch v4): optional libblkid second probe stage.
 * Compiled only with -DWITH_BLKID=ON; the default build is unaffected and this
 * file reduces to a single typedef (kept non-empty for ISO C).
 */
#include "w32_lsblk.h"
#ifdef WITH_BLKID
#include <blkid.h>
#include <stdio.h>
#include "posix_blk_fd.h"
#include "w32_trace.h"

static void take(blkid_probe pr, const char *key, char *dst, size_t n)
{
	const char *v = NULL;
	if (!dst || !n || dst[0]) return;   /* never overwrite native results */
	if (blkid_probe_lookup_value(pr, key, &v, NULL) == 0 && v && *v)
		snprintf(dst, n, "%s", v);
}
void w32_blkid_probe(const char *path, uint64_t off, uint64_t size,
		     char *fs, size_t fssz, char *ver, size_t versz,
		     char *label, size_t lblsz, char *uuid, size_t uuidsz)
{
	blkid_probe pr;
	int fd;
	if (!path || !fs || fs[0]) return;
	fd = ul_blk_open(path, 0);
	if (fd < 0) return;
	pr = blkid_new_probe();
	if (!pr) { ul_blk_close(fd); return; }
	if (blkid_probe_set_device(pr, fd, (blkid_loff_t) off, (blkid_loff_t) size) != 0) {
		blkid_free_probe(pr);   /* fd not adopted yet */
		ul_blk_close(fd);
		return;
	}
	/* ownership of fd is transferred to the probe: blkid_free_probe closes it */
	blkid_probe_enable_superblocks(pr, 1);
	blkid_probe_set_superblocks_flags(pr, BLKID_SUBLKS_TYPE | BLKID_SUBLKS_VERSION |
					      BLKID_SUBLKS_LABEL | BLKID_SUBLKS_UUID);
	blkid_probe_enable_partitions(pr, 0);
	if (blkid_do_safeprobe(pr) == 0) {
		take(pr, "TYPE",    fs,    fssz);
		take(pr, "VERSION", ver,   versz);
		take(pr, "LABEL",   label, lblsz);
		take(pr, "UUID",    uuid,  uuidsz);
		TR(PROBE, "blkid %s off=%llu -> %s", path,
		   (unsigned long long) off, fs[0] ? fs : "(none)");
	}
	blkid_free_probe(pr);
}
#else
typedef int ul_w32_blkid_disabled;
#endif
