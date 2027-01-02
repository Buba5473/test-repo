/* Замена libblkid: выровненное чтение сырых секторов + распознавание суперблоков.
   Читает раздел прямо со смещением на физическом диске — не нужны фиктивные пути. */
#include "w32_lsblk.h"
#include "w32_trace.h"
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifndef PROBE_BUF_SIZE
#define PROBE_BUF_SIZE (68 * 1024)
#endif

/* Reusable aligned buffer: probe does hundreds of small reads. */
static void *g_scratch;
static void *scratch_buf(void)
{
	if (!g_scratch) g_scratch = _aligned_malloc(PROBE_BUF_SIZE, 4096);
	return g_scratch;
}
void w32_probe_cleanup(void)
{
	if (g_scratch) { _aligned_free(g_scratch); g_scratch = NULL; }
}

int w32_read_at(HANDLE h, uint64_t pos, void *buf, size_t n, uint32_t sec)
{
    LARGE_INTEGER li;
    DWORD got = 0;
    uint64_t a0, a1;
    size_t len, skip;
    void *tmp;
    int ok, dyn = 0;

    if (!h || h == INVALID_HANDLE_VALUE || !n) return 0;
    if (sec < 512) sec = 512;

    a0 = (pos / sec) * sec;
    a1 = ((pos + n + sec - 1) / sec) * sec;
    len = (size_t)(a1 - a0);
    if (len > (1u << 20)) return 0;
    if (a0 > (uint64_t) INT64_MAX || a1 > (uint64_t) INT64_MAX) return 0;
    if (len <= PROBE_BUF_SIZE && sec <= 4096) {
        tmp = scratch_buf();
        if (!tmp) return 0;
    } else {
        tmp = _aligned_malloc(len, sec);
        if (!tmp) return 0;
        dyn = 1;
    }

    li.QuadPart = (LONGLONG) a0;
    ok = SetFilePointerEx(h, li, NULL, FILE_BEGIN) &&
         ReadFile(h, tmp, (DWORD) len, &got, NULL);
    skip = (size_t)(pos - a0);
    if (ok && got >= skip + n)
        memcpy(buf, (const char *) tmp + skip, n);
    else
        ok = 0;
    if (!ok) TR(PROBE, "read FAIL off=%llu n=%llu sec=%lu err=%lu",
        (unsigned long long) pos, (unsigned long long) n, (unsigned long) sec,
                (unsigned long) GetLastError());
    if (dyn) _aligned_free(tmp);
    return ok;
}

static void fmt_uuid(char *out, size_t n, const unsigned char *u)
{
    snprintf(out, n,
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        u[0],u[1],u[2],u[3],u[4],u[5],u[6],u[7],
        u[8],u[9],u[10],u[11],u[12],u[13],u[14],u[15]);
}
static void cpy_trim(char *dst, size_t n, const unsigned char *src, size_t len)
{
    size_t i = 0;
    while (i < len && i + 1 < n && src[i]) { dst[i] = (char) src[i]; i++; }
    dst[i] = 0;
    while (i && (dst[i-1] == ' ' || dst[i-1] == '\t')) dst[--i] = 0;
}
static uint32_t le32(const unsigned char *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static uint64_t le64(const unsigned char *p)
{ return (uint64_t)le32(p) | ((uint64_t)le32(p+4) << 32); }

/* ---- B: extended signature set -----------------------------------------
 * Offsets and magics follow libblkid v2.42.4 superblocks. Where only TYPE is
 * extracted (jfs / hfsplus / reiserfs / LUKS2 secondary), LABEL/UUID stay
 * API-EXT TODOs: their in-superblock offsets must be taken from the matching
 * libblkid module before enabling -- guessing them would emit wrong data.
 */
static int rd_at(HANDLE h, uint64_t off, uint64_t len, uint64_t pos,
		 void *buf, size_t n, uint32_t sec)
{
	if (len < pos + (uint64_t) n) return 0;   /* never cross the partition end */
	return w32_read_at(h, off + pos, buf, n, sec);
}
static uint32_t be32(const unsigned char *p)
{
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
        ((uint32_t) p[2] << 8)  | (uint32_t) p[3];
}
static void put(char *dst, size_t n, const char *src)
{ if (dst && n) snprintf(dst, n, "%s", src); }
/* UTF-16LE volume name (f2fs) -> UTF-8, stops at the first NUL */
static void utf16le_str(char *dst, size_t n, const unsigned char *src, size_t bytes)
{
	wchar_t w[256];
	size_t i, cnt = bytes / 2;
	if (!dst || !n) return;
	dst[0] = 0;
	if (cnt > 255) cnt = 255;
	for (i = 0; i < cnt; i++) {
		w[i] = (wchar_t) ((unsigned) src[i*2] | ((unsigned) src[i*2+1] << 8));
		if (!w[i]) break;
	}
	w[i] = 0;
	WideCharToMultiByte(CP_UTF8, 0, w, -1, dst, (int) n, NULL, NULL);
}
void w32_probe_fs(HANDLE h, uint64_t off, uint64_t len, uint32_t sec,
		  char *fs, size_t fssz, char *ver, size_t versz,
		  char *label, size_t lblsz, char *uuid, size_t uuidsz)
{
	unsigned char b[4096];   /* first 4K, never clobbered by auxiliary reads */
	unsigned char s[4096];
	unsigned char t[16];
	int i;

	fs[0] = ver[0] = label[0] = uuid[0] = 0;
	if (len < 4096) return;
	TR(PROBE, "probe off=%llu len=%llu sec=%lu",
	   (unsigned long long) off, (unsigned long long) len, (unsigned long) sec);
	if (!w32_read_at(h, off, b, sizeof(b), sec)) return;

	/* --- LUKS1 / LUKS2 primary header --- */
	if (!memcmp(b, "LUKS\xba\xbe", 6)) {
		unsigned v = (unsigned) (b[6] << 8 | b[7]);
		put(fs, fssz, "crypto_LUKS");
		snprintf(ver, versz, "%u", v);
		cpy_trim(uuid, uuidsz, b + 168, 40);
		if (v == 2) cpy_trim(label, lblsz, b + 24, 48);
		return;
	}
	/* --- BitLocker --- */
	if (!memcmp(b + 3, "-FVE-FS-", 8)) { put(fs, fssz, "BitLocker"); return; }
	/* --- XFS --- */
	if (!memcmp(b, "XFSB", 4)) {
		put(fs, fssz, "xfs"); put(ver, versz, "5");
		fmt_uuid(uuid, uuidsz, b + 32);
		cpy_trim(label, lblsz, b + 108, 12);
		return;
	}
	/* --- NTFS --- */
	if (!memcmp(b + 3, "NTFS    ", 8)) {
		put(fs, fssz, "ntfs"); put(ver, versz, "3.1");
		snprintf(uuid, uuidsz, "%016llX", (unsigned long long) le64(b + 72));
		return;
	}
	/* --- exFAT --- */
	if (!memcmp(b + 3, "EXFAT   ", 8)) {
		uint32_t sn = le32(b + 100);
		put(fs, fssz, "exfat");
		snprintf(uuid, uuidsz, "%04X-%04X", sn >> 16, sn & 0xffff);
		return;
	}
	/* --- FAT32 / FAT16 / FAT12 --- */
	if (!memcmp(b + 82, "FAT32   ", 8)) {
		uint32_t sn = le32(b + 67);
		put(fs, fssz, "vfat"); put(ver, versz, "FAT32");
		snprintf(uuid, uuidsz, "%04X-%04X", sn >> 16, sn & 0xffff);
		cpy_trim(label, lblsz, b + 71, 11);
		return;
	}
	if (!memcmp(b + 54, "FAT16   ", 8) || !memcmp(b + 54, "FAT12   ", 8)) {
		uint32_t sn = le32(b + 39);
		put(fs, fssz, "vfat");
		snprintf(ver, versz, "%c%c%c%c%c", b[54], b[55], b[56], b[57], b[58]);
		snprintf(uuid, uuidsz, "%04X-%04X", sn >> 16, sn & 0xffff);
		cpy_trim(label, lblsz, b + 43, 11);
		return;
	}
	/* --- LVM2 PV: LABELONE may live in any of the first four sectors --- */
	for (i = 0; i < 4; i++)
		if (!memcmp(b + i * 512, "LABELONE", 8)) {
			put(fs, fssz, "LVM2_member"); return;
		}
	/* --- swap: signature at pagesize-10, header always at offset 0 --- */
	{
		static const uint32_t ps[] = { 4096, 8192, 16384, 32768, 65536 };
		for (i = 0; i < (int) (sizeof(ps) / sizeof(ps[0])); i++) {
			uint64_t sig = (uint64_t) ps[i] - 10;
			const unsigned char *p;
			if (sig + 10 <= sizeof(b)) p = b + sig;
			else {
				if (!rd_at(h, off, len, sig, t, 10, sec)) continue;
				p = t;
			}
			if (!memcmp(p, "SWAPSPACE2", 10) || !memcmp(p, "SWAP-SPACE", 10)) {
				put(fs, fssz, "swap"); put(ver, versz, "1");
				fmt_uuid(uuid, uuidsz, b + 1036);
				cpy_trim(label, lblsz, b + 1052, 15);
				return;
			}
		}
	}
	/* --- squashfs (LE "hsqs" / BE "sqsh") --- */
	if (!memcmp(b, "hsqs", 4) || !memcmp(b, "sqsh", 4)) {
		put(fs, fssz, "squashfs"); return;
	}
	/* --- cramfs (either byte order) --- */
	if (le32(b) == 0x28cd3d45u || be32(b) == 0x28cd3d45u) {
		put(fs, fssz, "cramfs"); return;
	}
	/* --- romfs: volume name follows the 16-byte header --- */
	if (!memcmp(b, "-rom1fs-", 8)) {
		put(fs, fssz, "romfs");
		cpy_trim(label, lblsz, b + 16, 256);
		return;
	}
	/* --- f2fs: superblock #1 at 1K --- */
	if (!memcmp(b + 0x400, "\x10\x20\xf5\xf2", 4)) {
		put(fs, fssz, "f2fs");
		fmt_uuid(uuid, uuidsz, b + 0x400 + 0x6c);
		utf16le_str(label, lblsz, b + 0x400 + 0x7c, 512);
		return;
	}
	/* --- minix v1/v2/v3, LE and BE --- */
	{
		static const struct { unsigned char m[2]; const char *v; int at18; } mx[] = {
			{{0x7f,0x13},"1",0}, {{0x8f,0x13},"1",0},
			{{0x13,0x7f},"1",0}, {{0x13,0x8f},"1",0},
			{{0x68,0x24},"2",0}, {{0x78,0x24},"2",0},
			{{0x24,0x68},"2",0}, {{0x24,0x78},"2",0},
			{{0x5a,0x4d},"3",1}, {{0x4d,0x5a},"3",1}
		};
		for (i = 0; i < (int) (sizeof(mx) / sizeof(mx[0])); i++) {
			const unsigned char *p = b + 0x400 + (mx[i].at18 ? 0x18 : 0x10);
			if (p[0] == mx[i].m[0] && p[1] == mx[i].m[1]) {
				put(fs, fssz, "minix"); put(ver, versz, mx[i].v); return;
			}
		}
	}
	/* --- HFS+ / HFS wrapper (magic at 1K) --- */
	if (b[1024] == 'H' && (b[1025] == '+' || b[1025] == 'X')) {
		put(fs, fssz, "hfsplus"); return;
	}
	if (b[1024] == 'B' && b[1025] == 'D') { put(fs, fssz, "hfs"); return; }
	/* --- ISO 9660 PVD / UDF VRS / JFS, all around 32K --- */
	if (rd_at(h, off, len, 32768, s, 512, sec)) {
		if ((s[0] == 1 || s[0] == 2) && !memcmp(s + 1, "CD001", 5)) {
			put(fs, fssz, "iso9660");
			cpy_trim(label, lblsz, s + 40, 32);
			return;
		}
		if (!s[0] && (!memcmp(s + 1, "BEA01", 5) || !memcmp(s + 1, "BOOT2", 5))) {
			put(fs, fssz, "udf"); return;
		}
		if (!memcmp(s, "JFS1", 4)) { put(fs, fssz, "jfs"); return; }
	}
	if (rd_at(h, off, len, 34816, t, 8, sec) && !t[0] &&
	    (!memcmp(t + 1, "NSR02", 5) || !memcmp(t + 1, "NSR03", 5))) {
		put(fs, fssz, "udf"); return;
	}
	/* --- reiserfs: old super at 8K+64, current at 64K+64 --- */
	{
		static const uint64_t ro[] = { 0x2040, 0x10040 };
		for (i = 0; i < 2; i++) {
			if (!rd_at(h, off, len, ro[i], t, 10, sec)) continue;
			if (!memcmp(t, "ReIsErFs", 8) || !memcmp(t, "ReIsEr2Fs", 9) ||
			    !memcmp(t, "ReIsEr3Fs", 9)) {
				put(fs, fssz, "reiserfs"); return;
			}
		}
	}
	/* --- ext2/3/4 --- */
	if (rd_at(h, off, len, 1024, s, 512, sec) && s[56] == 0x53 && s[57] == 0xef) {
		uint32_t incompat = le32(s + 96), compat = le32(s + 92);
		put(fs, fssz, (incompat & 0x0040) ? "ext4" :
			      (compat   & 0x0004) ? "ext3" : "ext2");
		put(ver, versz, le32(s + 76) ? "2.0" : "1.0");
		fmt_uuid(uuid, uuidsz, s + 104);
		cpy_trim(label, lblsz, s + 120, 16);
		return;
	}
	/* --- btrfs (label field ends at 0x22b, hence a 1K window) --- */
	if (rd_at(h, off, len, 65536, s, 1024, sec) && !memcmp(s + 64, "_BHRfS_M", 8)) {
		put(fs, fssz, "btrfs");
		fmt_uuid(uuid, uuidsz, s + 32);
		cpy_trim(label, lblsz, s + 299, 255);
		return;
	}
	/* --- Linux MD raid: 1.2 @4K, 1.1 @0, 1.0 @end-8K, 0.90 @end-64K --- */
	{
		uint64_t sb[4];
		const char *mv[4];
		int n = 0;
		sb[n] = 4096; mv[n++] = "1.2";
		sb[n] = 0;    mv[n++] = "1.1";
		if (len > 0x2000)  { sb[n] = (len & ~(uint64_t) 0xfff)  - 0x2000;  mv[n++] = "1.0"; }
		if (len > 0x10000) { sb[n] = (len & ~(uint64_t) 0xffff) - 0x10000; mv[n++] = "0.90"; }
		for (i = 0; i < n; i++) {
			if (!rd_at(h, off, len, sb[i], t, 4, sec)) continue;
			if (le32(t) == 0xa92b4efcu) {
				put(fs, fssz, "linux_raid_member");
				put(ver, versz, mv[i]);
				return;
			}
		}
	}
	/* --- LUKS2 secondary header (primary damaged); UUID lives in the JSON
	 *     area, so only TYPE/VERSION are reported here. --- */
	{
		static const uint64_t lo[] = { 0x4000, 0x8000, 0x10000, 0x20000,
					      0x40000, 0x80000, 0x100000,
					      0x200000, 0x400000 };
		for (i = 0; i < (int) (sizeof(lo) / sizeof(lo[0])); i++) {
			if (!rd_at(h, off, len, lo[i], t, 8, sec)) continue;
			if (!memcmp(t, "SKUL\xba\xbe", 6)) {
				put(fs, fssz, "crypto_LUKS");
				snprintf(ver, versz, "%u", (unsigned) (t[6] << 8 | t[7]));
				return;
			}
		}
	}
}
