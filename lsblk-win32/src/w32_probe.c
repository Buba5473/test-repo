/* Замена libblkid: выровненное чтение сырых секторов + распознавание суперблоков.
   Читает раздел прямо со смещением на физическом диске — не нужны фиктивные пути. */
#include "w32_lsblk.h"
#include "w32_trace.h"
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* Переиспользуемый выровненный буфер: probe делает сотни мелких чтений. */
static void *scratch_buf(void)
{
    static void *p;
    if (!p) p = _aligned_malloc(8192, 4096);
    return p;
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

    if (len <= 8192 && sec <= 4096) {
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
    if (!ok) TR(PROBE, "read FAIL off=%llu n=%zu sec=%lu err=%lu",
                (unsigned long long) pos, n, (unsigned long) sec,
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

void w32_probe_fs(HANDLE h, uint64_t off, uint64_t len, uint32_t sec,
                  char *fs, size_t fssz, char *ver, size_t versz,
                  char *label, size_t lblsz, char *uuid, size_t uuidsz)
{
    unsigned char b[4096];
    fs[0] = ver[0] = label[0] = uuid[0] = 0;
    if (len < 4096) return;   /* не заглядываем в соседний раздел */
    TR(PROBE, "probe off=%llu len=%llu sec=%lu",
       (unsigned long long) off, (unsigned long long) len, (unsigned long) sec);
    if (!w32_read_at(h, off, b, 4096, sec)) return;

    /* --- LUKS --- */
    if (!memcmp(b, "LUKS\xba\xbe", 6)) {
        snprintf(fs, fssz, "crypto_LUKS");
        snprintf(ver, versz, "%u", (unsigned)(b[6] << 8 | b[7]));
        cpy_trim(uuid, uuidsz, b + 168, 40);
        return;
    }
    /* --- BitLocker --- */
    if (!memcmp(b + 3, "-FVE-FS-", 8)) { snprintf(fs, fssz, "BitLocker"); return; }
    /* --- XFS --- */
    if (!memcmp(b, "XFSB", 4)) {
        snprintf(fs, fssz, "xfs"); snprintf(ver, versz, "5");
        fmt_uuid(uuid, uuidsz, b + 32);
        cpy_trim(label, lblsz, b + 108, 12);
        return;
    }
    /* --- NTFS --- */
    if (!memcmp(b + 3, "NTFS    ", 8)) {
        snprintf(fs, fssz, "ntfs"); snprintf(ver, versz, "3.1");
        snprintf(uuid, uuidsz, "%016llX", (unsigned long long) le64(b + 72));
        return;
    }
    /* --- exFAT --- */
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        uint32_t s = le32(b + 100);
        snprintf(fs, fssz, "exfat");
        snprintf(uuid, uuidsz, "%04X-%04X", s >> 16, s & 0xffff);
        return;
    }
    /* --- FAT --- */
    if (!memcmp(b + 82, "FAT32   ", 8)) {
        uint32_t s = le32(b + 67);
        snprintf(fs, fssz, "vfat"); snprintf(ver, versz, "FAT32");
        snprintf(uuid, uuidsz, "%04X-%04X", s >> 16, s & 0xffff);
        cpy_trim(label, lblsz, b + 71, 11);
        return;
    }
    if (!memcmp(b + 54, "FAT16   ", 8) || !memcmp(b + 54, "FAT12   ", 8)) {
        uint32_t s = le32(b + 39);
        snprintf(fs, fssz, "vfat");
        snprintf(ver, versz, "%c%c%c%c%c", b[54],b[55],b[56],b[57],b[58]);
        snprintf(uuid, uuidsz, "%04X-%04X", s >> 16, s & 0xffff);
        cpy_trim(label, lblsz, b + 43, 11);
        return;
    }
    /* --- LVM2 PV --- */
    if (!memcmp(b + 512, "LABELONE", 8) || !memcmp(b, "LABELONE", 8)) {
        snprintf(fs, fssz, "LVM2_member"); return;
    }
    /* --- swap --- */
    if (!memcmp(b + 4086, "SWAPSPACE2", 10) || !memcmp(b + 4086, "SWAP-SPACE", 10)) {
        snprintf(fs, fssz, "swap"); snprintf(ver, versz, "1");
        fmt_uuid(uuid, uuidsz, b + 1036);
        cpy_trim(label, lblsz, b + 1052, 15);
        return;
    }
    /* --- squashfs --- */
    if (!memcmp(b, "hsqs", 4)) { snprintf(fs, fssz, "squashfs"); return; }

    /* --- ext2/3/4 --- */
    if (len > 2048 && w32_read_at(h, off + 1024, b, 512, sec) &&
        b[56] == 0x53 && b[57] == 0xef) {
        uint32_t incompat = le32(b + 96);
        uint32_t compat   = le32(b + 92);
        const char *t = (incompat & 0x0040) ? "ext4" :
                        (compat   & 0x0004) ? "ext3" : "ext2";
        snprintf(fs, fssz, "%s", t);
        snprintf(ver, versz, "%s", le32(b + 76) ? "2.0" : "1.0");
        fmt_uuid(uuid, uuidsz, b + 104);
        cpy_trim(label, lblsz, b + 120, 16);
        return;
    }
    /* --- Linux MD raid (super 1.2) --- */
    if (len > 8192 && w32_read_at(h, off + 4096, b, 64, sec) &&
        le32(b) == 0xa92b4efcu) {
        snprintf(fs, fssz, "linux_raid_member"); return;
    }
    /* --- btrfs --- */
    if (len > 65536 + 512 && w32_read_at(h, off + 65536, b, 512, sec) &&
        !memcmp(b + 64, "_BHRfS_M", 8)) {
        snprintf(fs, fssz, "btrfs");
        fmt_uuid(uuid, uuidsz, b + 32);
        cpy_trim(label, lblsz, b + 299, 255);
        return;
    }
}
