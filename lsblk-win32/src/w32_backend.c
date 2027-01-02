/* Полностью нативный сканер: CfgMgr32 + IOCTL_STORAGE/DISK/VOLUME + Volume API
   + WMI Storage Management API для Storage Spaces. Заменяет devtree.c/mnt.c/properties.c. */
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <ntddscsi.h>
#include <cfgmgr32.h>
#include <aclapi.h>
#include <sddl.h>
#ifdef WITH_WMI
# include <wbemidl.h>
# include <oleauto.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <err.h>
#include "w32_lsblk.h"
#include "w32_trace.h"

/* Storage property ids verified against ntddstor.h (SDK); the _Static_assert
 * guards below protect against SDK drift. QOK: never read a field the driver
 * did not actually return (partial descriptors must not yield fake zeros). */
#define P_ADAPTER 1
#define QOK(t, f, got) ((got) >= offsetof(t, f) + sizeof(((t *)0)->f))
#define P_SEEK   7
#define P_TRIM   8
#define P_ALIGN  6
#define BUS_SPACES 16
_Static_assert(P_SEEK  == StorageDeviceSeekPenaltyProperty,  "SeekPenalty id drift");
_Static_assert(P_TRIM  == StorageDeviceTrimProperty,         "Trim id drift");
_Static_assert(P_ALIGN == StorageAccessAlignmentProperty,    "Alignment id drift");
_Static_assert(BUS_SPACES == BusTypeSpaces,                  "BusTypeSpaces drift");
#ifdef HAVE_LB_PROVISIONING
# define P_LBPROV 11
_Static_assert(P_LBPROV == StorageDeviceLBProvisioningProperty, "LBProvisioning id drift");
#endif

typedef struct { DWORD Version, Size; BOOLEAN IncursSeekPenalty; } q_seek_t;
typedef struct { DWORD Version, Size; BOOLEAN TrimEnabled; }       q_trim_t;
typedef struct { DWORD Version, Size, BytesPerLogicalSector,
                 BytesPerPhysicalSector, BytesOffsetForSectorAlignment; } q_align_t;
typedef struct { DWORD Version, Size, MaximumTransferLength,
    MaximumPhysicalPages, AlignmentRequirement; } q_adapter_t;
_Static_assert(P_ADAPTER == StorageAdapterProperty, "Adapter id drift");

/* ---------------- утилиты ---------------- */
static void trim(char *s)
{
    char *p = s; size_t n;
    if (!s) return;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    n = strlen(s);
    while (n && (s[n-1]==' '||s[n-1]=='\t'||s[n-1]=='\r'||s[n-1]=='\n')) s[--n] = 0;
}
static void w2u(const wchar_t *w, char *out, size_t n)
{
    out[0] = 0;
    if (w && !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int) n, NULL, NULL))
        TR(VOL, "w2u: conversion failed/truncated err=%lu", (unsigned long) GetLastError());
}
static void guid_str(const GUID *g, char *out, size_t n)
{
    snprintf(out, n, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        (unsigned long) g->Data1, g->Data2, g->Data3,
        g->Data4[0],g->Data4[1],g->Data4[2],g->Data4[3],
        g->Data4[4],g->Data4[5],g->Data4[6],g->Data4[7]);
}
static const char *bus_name(int b)
{
    switch (b) {
    case BusTypeNvme: return "nvme";
    case BusTypeSata: return "sata";
    case BusTypeAta:  return "ata";
    case BusTypeUsb:  return "usb";
    case BusTypeSas:  return "sas";
    case BusTypeScsi: return "scsi";
    case BusTypeiScsi:return "iscsi";
    case BusTypeFibre:return "fc";
    case BusTypeSd: case BusTypeMmc: return "mmc";
    case BusType1394: return "firewire";
    case BUS_SPACES:  return "spaces";
    case BusTypeVirtual: case BusTypeFileBackedVirtual: return "virtual";
    case BusTypeRAID: return "raid";
    default: return "";
    }
}
static DWORD query(HANDLE h, int id, void *buf, DWORD sz)
{
    STORAGE_PROPERTY_QUERY q;
    DWORD got = 0;
    memset(&q, 0, sizeof(q));
    q.PropertyId = (STORAGE_PROPERTY_ID) id;
    q.QueryType  = PropertyStandardQuery;
    memset(buf, 0, sz);
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf, sz, &got, NULL))
        return 0;
    return got;
}

/* Строки драйвера могут быть без NUL: копируем строго в пределах дескриптора. */
static void copy_desc(char *dst, size_t dn, const BYTE *prop, DWORD lim, DWORD off)
{
    size_t n;
    if (!off || off >= lim) return;
    n = strnlen((const char *) prop + off, lim - off);
    snprintf(dst, dn, "%.*s", (int) n, (const char *) prop + off);
    trim(dst);
}

static w32_dev_t *dev_new(w32_list_t *L, int kind)
{
    w32_dev_t *d = (w32_dev_t *) calloc(1, sizeof(*d));
    if (!d) return NULL;
    if (L->n == L->cap) {
        size_t nc = L->cap ? L->cap * 2 : 32;
        w32_dev_t **nv = (w32_dev_t **) realloc(L->v, nc * sizeof(*nv));
        if (!nv) { free(d); return NULL; }
        L->v = nv; L->cap = nc;
    }
    d->kind = kind; d->fsuse = -1; d->logsec = 512; d->physec = 512;
    d->minio = 512; d->optio = 0; d->ra = 0; d->rqsize = 0;
    d->ro = d->rm = d->rota = d->hotplug = -1;   /* -1 = неизвестно */
    d->wsame = d->dax = d->rnd = d->mq = d->disczero = -1;
    L->v[L->n++] = d;
    return d;
}
void w32_link(w32_dev_t *p, w32_dev_t *c)
{
    w32_dev_t **tmp;
    size_t i;
    if (!p || !c || p == c) return;
    for (i = 0; i < p->nchild; i++) if (p->child[i] == c) return;
    tmp = (w32_dev_t **) realloc(p->child, (p->nchild + 1) * sizeof(*tmp));
    if (!tmp) return;                 /* старый блок жив, связь не добавлена */
    p->child = tmp;
    tmp = (w32_dev_t **) realloc(c->parent, (c->nparent + 1) * sizeof(*tmp));
    if (!tmp) return;                 /* счётчики не тронуты — откат не нужен */
    c->parent = tmp;
    p->child[p->nchild++] = c;
    c->parent[c->nparent++] = p;
}
void w32_list_free(w32_list_t *l)
{
    size_t i;
    for (i = 0; i < l->n; i++) {
        if (l->v[i]->h && l->v[i]->h != INVALID_HANDLE_VALUE) CloseHandle(l->v[i]->h);
        free(l->v[i]->parent); free(l->v[i]->child); free(l->v[i]);
    }
    free(l->v);
    l->v = NULL; l->n = l->cap = 0;
}
static w32_dev_t *g_disk_idx[256];   /* O(1) поиск по номеру диска */

static w32_dev_t *find_disk(w32_list_t *L, uint32_t num)
{
    size_t i;
    if (num < 256 && g_disk_idx[num]) return g_disk_idx[num];
    for (i = 0; i < L->n; i++)
        if (L->v[i]->kind == W32_DISK && L->v[i]->disknum == num) return L->v[i];
    return NULL;
}

/* ---------------- диски и разделы ---------------- */
/* Defined below (tables live next to scan_disks); declared here because
 * add_partitions() uses them before their definition. */
static const char *gpt_type_name(const GUID *g);
static const char *mbr_type_name(unsigned char t);

static void add_partitions(w32_list_t *L, w32_dev_t *disk, HANDLE h)
{
    DWORD cap = 128, got = 0, i, sz;
    DRIVE_LAYOUT_INFORMATION_EX *lay;
    const char *pt;

    for (;;) {
        sz = (DWORD)(sizeof(DRIVE_LAYOUT_INFORMATION_EX) + cap * sizeof(PARTITION_INFORMATION_EX));
        lay = (DRIVE_LAYOUT_INFORMATION_EX *) calloc(1, sz);
        if (!lay) return;
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, lay, sz, &got, NULL))
            break;
        DWORD err = GetLastError();
        free(lay);
        if ((err == ERROR_INSUFFICIENT_BUFFER || err == ERROR_MORE_DATA) && cap < 4096) {
            cap *= 2; continue;
        }
        return;
    }

    pt = lay->PartitionStyle == PARTITION_STYLE_GPT ? "gpt" :
         lay->PartitionStyle == PARTITION_STYLE_MBR ? "dos" : "";
    snprintf(disk->pttype, sizeof(disk->pttype), "%s", pt);
    if (lay->PartitionStyle == PARTITION_STYLE_GPT)
        guid_str(&lay->Gpt.DiskId, disk->ptuuid, sizeof(disk->ptuuid));
    else if (lay->PartitionStyle == PARTITION_STYLE_MBR)
        snprintf(disk->ptuuid, sizeof(disk->ptuuid), "%08lx", (unsigned long) lay->Mbr.Signature);

    for (i = 0; i < lay->PartitionCount; i++) {
        PARTITION_INFORMATION_EX *pi = &lay->PartitionEntry[i];
        w32_dev_t *p;
        if (pi->PartitionLength.QuadPart <= 0) continue;
        if (lay->PartitionStyle == PARTITION_STYLE_MBR &&
            (pi->Mbr.PartitionType == PARTITION_ENTRY_UNUSED ||
             pi->Mbr.PartitionType == 0x05 ||   /* extended container */
             pi->Mbr.PartitionType == 0x0F ||
             pi->Mbr.PartitionType == 0x85)) continue;

        p = dev_new(L, W32_PART);
        if (!p) continue;
        p->disknum = disk->disknum;
        p->partnum = pi->PartitionNumber;
        p->partn   = (int) pi->PartitionNumber;
        p->pstart  = (uint64_t) pi->StartingOffset.QuadPart;
        p->plen    = (uint64_t) pi->PartitionLength.QuadPart;
        p->size    = p->plen;
        p->start   = p->pstart / (disk->logsec ? disk->logsec : 512);
        p->maj     = disk->maj;
        p->min     = disk->disknum * 256 + pi->PartitionNumber;
        p->logsec  = disk->logsec; p->physec = disk->physec;
        p->minio   = disk->minio;  p->optio  = disk->optio;
        p->ro      = disk->ro;     p->rm     = disk->rm;
        p->rota    = disk->rota;   p->hotplug = disk->hotplug;
		p->discgran = disk->discgran; p->discmax  = disk->discmax;
		p->discaln  = disk->discaln;  p->disczero = disk->disczero;
        p->read_ok = disk->read_ok;
        snprintf(p->name, sizeof(p->name), "PhysicalDrive%lu-part%lu",
                 (unsigned long) disk->disknum, (unsigned long) pi->PartitionNumber);
        snprintf(p->path, sizeof(p->path), "\\\\?\\GLOBALROOT\\Device\\Harddisk%lu\\Partition%lu",
                 (unsigned long) disk->disknum, (unsigned long) pi->PartitionNumber);
        snprintf(p->type, sizeof(p->type), "part");
        snprintf(p->tran, sizeof(p->tran), "%s", disk->tran);
        snprintf(p->pttype, sizeof(p->pttype), "%s", pt);

        if (pi->PartitionStyle == PARTITION_STYLE_GPT) {
            guid_str(&pi->Gpt.PartitionId, p->partuuid, sizeof(p->partuuid));
            guid_str(&pi->Gpt.PartitionType, p->parttype, sizeof(p->parttype));
            w2u(pi->Gpt.Name, p->partlabel, sizeof(p->partlabel));
            p->partflags = pi->Gpt.Attributes;
            { const char *tn = gpt_type_name(&pi->Gpt.PartitionType);
            if (tn) snprintf(p->parttypename, sizeof(p->parttypename), "%s", tn); }
        } else if (pi->PartitionStyle == PARTITION_STYLE_MBR) {
            snprintf(p->parttype, sizeof(p->parttype), "0x%02x", pi->Mbr.PartitionType);
            { const char *tn = mbr_type_name(pi->Mbr.PartitionType);
              if (tn) snprintf(p->parttypename, sizeof(p->parttypename), "%s", tn); }
            p->partflags = pi->Mbr.BootIndicator ? 0x80 : 0;
        }
        /* нативное распознавание ФС прямо по смещению раздела на диске */
        if (disk->read_ok)
            w32_probe_fs(h, p->pstart, p->plen, disk->logsec,
                         p->fstype, sizeof(p->fstype), p->fsver, sizeof(p->fsver),
                         p->label, sizeof(p->label), p->uuid, sizeof(p->uuid));
        TR(SCAN, "part %lu:%lu off=%llu len=%llu fs=%s",
           (unsigned long) disk->disknum, (unsigned long) pi->PartitionNumber,
           (unsigned long long) p->pstart, (unsigned long long) p->plen,
           p->fstype[0] ? p->fstype : "(none)");
        w32_link(disk, p);
    }
    free(lay);
}

/* WWN: VPD page 0x83 designators via StorageDeviceUniqueIdProperty.
 * Prefer NAA (type 3), fall back to EUI64 (type 2); LU association only. */
static void query_wwn(HANDLE h, char *out, size_t n)
{
	BYTE buf[1024];
	DWORD got = query(h, StorageDeviceUniqueIdProperty, buf, sizeof(buf));
	STORAGE_DEVICE_ID_DESCRIPTOR *id;
	BYTE *p, *end, *best = NULL;
	DWORD bestlen = 0;
	int besttype = 0;
	if (got < sizeof(*id)) return;
	id = (STORAGE_DEVICE_ID_DESCRIPTOR *) buf;
	if (id->Size > got || id->Size < sizeof(*id)) return;
	end = buf + id->Size;
	for (p = id->Identifiers; p + 4 <= end; ) {
		BYTE type = p[1] & 0x0f, assoc = (p[1] >> 4) & 0x03;
		DWORD dlen = p[3];
		if (p + 4 + dlen > end) break;
		if (assoc == 0 && dlen >= 8 && (type == 2 || type == 3) &&
		    (besttype != 3 || type == 3)) {
			best = p + 4; bestlen = dlen; besttype = type;
		}
		p += 4 + dlen;
	}
	if (best && n > 3) {
		size_t k = 0, i;
		out[k++] = '0'; out[k++] = 'x';
		for (i = 0; i < bestlen && k + 2 < n; i++)
			k += (size_t) snprintf(out + k, n - k, "%02x", best[i]);
		out[k] = 0;
	}
}
/* OWNER/GROUP/MODE from the device security descriptor.
 * \\.\PhysicalDriveN is a RAW file object; some drivers expose kernel objects. */
static void sid_name(PSID sid, char *out, size_t n)
{
	wchar_t nm[256], dom[256];
	DWORD cn = ARRAYSIZE(nm), cd = ARRAYSIZE(dom);
	SID_NAME_USE use;
	if (!sid) return;
	if (LookupAccountSidW(NULL, sid, nm, &cn, dom, &cd, &use)) {
		w2u(nm, out, n);
	} else {
		LPWSTR s = NULL;
		if (ConvertSidToStringSidW(sid, &s)) { w2u(s, out, n); LocalFree(s); }
	}
}
static void query_security(HANDLE h, w32_dev_t *d)
{
	PSID so = NULL, sg = NULL;
	PACL dacl = NULL;
	PSECURITY_DESCRIPTOR sd = NULL;
	SECURITY_INFORMATION si = OWNER_SECURITY_INFORMATION |
		GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
	TRUSTEE_W tr;
	ACCESS_MASK am;
	DWORD rc;
	char m[11] = "b---------";
	int i;
	rc = GetSecurityInfo(h, SE_FILE_OBJECT, si, &so, &sg, &dacl, NULL, &sd);
	if (rc != ERROR_SUCCESS)
		rc = GetSecurityInfo(h, SE_KERNEL_OBJECT, si, &so, &sg, &dacl, NULL, &sd);
	if (rc != ERROR_SUCCESS) return;   /* нет READ_CONTROL — колонки пустые */
	sid_name(so, d->owner, sizeof(d->owner));
	sid_name(sg, d->group, sizeof(d->group));
	if (dacl) {
		SID_IDENTIFIER_AUTHORITY wa = SECURITY_WORLD_SID_AUTHORITY;
		SID world = { SID_REVISION, 1, wa, { SECURITY_WORLD_RID } };
		PSID sids[3]; sids[0] = so; sids[1] = sg; sids[2] = &world;
		for (i = 0; i < 3; i++) {
			if (!sids[i]) continue;
			BuildTrusteeWithSidW(&tr, sids[i]);
			if (GetEffectiveRightsFromAclW(dacl, &tr, &am) != ERROR_SUCCESS) continue;
			m[1 + i*3] = (am & (GENERIC_READ | FILE_GENERIC_READ | READ_CONTROL)) ? 'r' : '-';
			m[2 + i*3] = (am & (GENERIC_WRITE | FILE_GENERIC_WRITE | WRITE_DAC)) ? 'w' : '-';
		}
	} else {
		memcpy(m + 1, "rw-rw-rw-", 9);   /* NULL DACL: unrestricted access */
	}
	if (d->ro == 1) { m[2] = m[5] = m[8] = '-'; }
	snprintf(d->mode, sizeof(d->mode), "%s", m);
	if (sd) LocalFree(sd);
}
/* GPT partition type GUID -> name (mixed-endian byte encoding, as stored on disk). */
static const struct { const char *guid; const char *name; } gpt_types[] = {
    {"\x28\x73\x2a\xc1\x1f\xf8\xd2\x11\xba\x4b\x00\xa0\xc9\x3e\xc9\x3b", "EFI System"},
    {"\x16\xe3\xc9\xe3\x5c\x0b\xb8\x4d\x81\x7d\xf9\x2d\xf0\x02\x15\xae", "Microsoft reserved"},
    {"\xa2\xa0\xd0\xeb\xe5\xb9\x33\x44\x87\xc0\x68\xb6\xb7\x26\x99\xc7", "Microsoft basic data"},
    {"\xa4\xbb\x94\xde\xd1\x06\x40\x4d\xa1\x6a\xbf\xd5\x01\x79\xd6\xac", "Windows recovery"},
    {"\xaa\xc8\x08\x58\x8f\x7e\xe0\x42\x85\xd2\xe1\xe9\x04\x34\xcf\xb3", "Windows LDM metadata"},
    {"\xa0\x60\x9b\xaf\x31\x14\x62\x4f\xbc\x68\x33\x11\x71\x4a\x69\xad", "Windows LDM data"},
    {"\xaf\x3d\xc6\x0f\x83\x84\x72\x47\x8e\x79\x3d\x69\xd8\x47\x7d\xe4", "Linux filesystem"},
    {"\x6d\xfd\x57\x06\xab\xa4\xc4\x43\x84\xe5\x09\x33\xc8\x4b\x4f\x4f", "Linux swap"},
    {"\x79\xd3\xd6\xe6\x07\xf5\xc2\x44\xa2\x3c\x23\x8f\x2a\x3d\xf9\x28", "Linux LVM"},
    {"\x0f\x88\x9d\xa1\xfc\x05\x3b\x4d\xa0\x06\x74\x3f\x0f\x84\x91\x1e", "Linux RAID"},
    {"\x48\x61\x68\x21\x49\x64\x6f\x6e\x74\x4e\x65\x65\x64\x45\x46\x49", "BIOS boot"},
    {"\xef\x57\x34\x7c\x00\x00\xaa\x11\xaa\x11\x00\x30\x65\x43\xec\xac", "Apple APFS"},
    {"\x00\x53\x46\x48\x00\x00\xaa\x11\xaa\x11\x00\x30\x65\x43\xec\xac", "Apple HFS+"}
};
static const char *gpt_type_name(const GUID *g)
{
    size_t i;
    for (i = 0; i < sizeof(gpt_types)/sizeof(gpt_types[0]); i++)
        if (!memcmp(g, gpt_types[i].guid, 16)) return gpt_types[i].name;
    return NULL;
}
static const char *mbr_type_name(unsigned char t)
{
    switch (t) {
    case 0x01: return "FAT12";
    case 0x04: case 0x06: case 0x0e: return "FAT16";
    case 0x07: return "HPFS/NTFS/exFAT";
    case 0x0b: case 0x0c: return "FAT32";
    case 0x82: return "Linux swap";
    case 0x83: return "Linux";
    case 0x8e: return "Linux LVM";
    case 0xfd: return "Linux RAID";
    case 0xee: return "GPT protective";
    case 0xef: return "EFI System";
    default: return NULL;
    }
}
static void scan_disks(w32_list_t *L)
{
    ULONG len = 0;
    wchar_t *list;
    CONFIGRET cr;
    DWORD got = 0;

    cr = CM_Get_Device_Interface_List_SizeW(&len, (LPGUID) &GUID_DEVINTERFACE_DISK,
                                            NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS || len < 2) return;
    list = (wchar_t *) calloc(len, sizeof(wchar_t));
    if (!list) return;
    if (CM_Get_Device_Interface_ListW((LPGUID) &GUID_DEVINTERFACE_DISK, NULL, list, len,
                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) {
        free(list); return;
    }

    for (wchar_t *it = list; *it; it += wcslen(it) + 1) {
        HANDLE h = CreateFileW(it, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        int read_ok = (h != INVALID_HANDLE_VALUE);
        STORAGE_DEVICE_NUMBER sdn = {0};
        DISK_GEOMETRY_EX dg = {0};
        GET_LENGTH_INFORMATION li = {0};
        BYTE prop[2048];
        STORAGE_DEVICE_DESCRIPTOR *sd = NULL;
        SCSI_ADDRESS sa = {0};
        q_seek_t seek; q_trim_t trm; q_align_t al;
        w32_dev_t *d;

        if (!read_ok)   /* без прав администратора сырое чтение запрещено, IOCTL доступны */
            h = CreateFileW(it, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (!DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
                             &sdn, sizeof(sdn), &got, NULL)) { CloseHandle(h); continue; }
        if (find_disk(L, sdn.DeviceNumber)) { CloseHandle(h); continue; }

        d = dev_new(L, W32_DISK);
        if (!d) { CloseHandle(h); continue; }
        d->disknum = sdn.DeviceNumber;
        if (sdn.DeviceNumber < 256) g_disk_idx[sdn.DeviceNumber] = d;
        d->maj = (uint32_t) sdn.DeviceType;
        d->min = sdn.DeviceNumber * 256;
        d->read_ok = read_ok;
        snprintf(d->name, sizeof(d->name), "PhysicalDrive%lu", (unsigned long) sdn.DeviceNumber);
        snprintf(d->path, sizeof(d->path), "\\\\.\\PhysicalDrive%lu", (unsigned long) sdn.DeviceNumber);
        snprintf(d->type, sizeof(d->type), "disk");
        snprintf(d->state, sizeof(d->state), "live");

        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &dg, sizeof(dg), &got, NULL)) {
            d->size   = (uint64_t) dg.DiskSize.QuadPart;
            d->logsec = dg.Geometry.BytesPerSector ? dg.Geometry.BytesPerSector : 512;
            d->physec = d->logsec;
        } else if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &li, sizeof(li), &got, NULL)) {
            d->size = (uint64_t) li.Length.QuadPart;
        }
        d->minio = d->logsec;

        {
            DWORD got = query(h, StorageDeviceProperty, prop, sizeof(prop));
            if (got >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
                DWORD lim;
                sd = (STORAGE_DEVICE_DESCRIPTOR *) prop;
                lim = sd->Size;
                if (lim > got) lim = got;
                if (lim > sizeof(prop)) lim = sizeof(prop);
                copy_desc(d->vendor, sizeof(d->vendor), prop, lim, sd->VendorIdOffset);
                copy_desc(d->model,  sizeof(d->model),  prop, lim, sd->ProductIdOffset);
                copy_desc(d->rev,    sizeof(d->rev),    prop, lim, sd->ProductRevisionOffset);
                copy_desc(d->serial, sizeof(d->serial), prop, lim, sd->SerialNumberOffset);
                d->rm = sd->RemovableMedia ? 1 : 0;
                snprintf(d->tran, sizeof(d->tran), "%s", bus_name((int) sd->BusType));
                d->hotplug = (sd->BusType == BusTypeUsb || sd->BusType == BusType1394 || d->rm) ? 1 : 0;
                if ((int) sd->BusType == BUS_SPACES) snprintf(d->type, sizeof(d->type), "lvm");
            }
        }
        { DWORD gq = query(h, P_SEEK, &seek, sizeof(seek));
        if (QOK(q_seek_t, IncursSeekPenalty, gq)) d->rota = seek.IncursSeekPenalty ? 1 : 0; }
        { DWORD gq = query(h, P_TRIM, &trm, sizeof(trm));
        if (QOK(q_trim_t, TrimEnabled, gq)) d->discgran = trm.TrimEnabled ? d->logsec : 0; }
        /* discmax: реальный максимум Windows не предоставляет — не выдумываем */
        DWORD gqa = query(h, P_ALIGN, &al, sizeof(al));
        if (QOK(q_align_t, BytesOffsetForSectorAlignment, gqa)) {
            if (al.BytesPerLogicalSector)  { d->logsec = al.BytesPerLogicalSector; d->minio = d->logsec; }
            if (al.BytesPerPhysicalSector) d->physec = al.BytesPerPhysicalSector;
            d->discaln = al.BytesOffsetForSectorAlignment;
        }
        /* RQ-SIZE / MIN-IO from the storage adapter (real values, not defaults) */
        {
            q_adapter_t ad;
            DWORD gq = query(h, P_ADAPTER, &ad, sizeof(ad));
            if (QOK(q_adapter_t, MaximumTransferLength, gq) && ad.MaximumTransferLength)
                d->rqsize = ad.MaximumTransferLength / 1024;   /* KiB */
            if (QOK(q_adapter_t, AlignmentRequirement, gq) && !d->minio)
                d->minio = ad.AlignmentRequirement + 1;
        }
        #ifdef HAVE_LB_PROVISIONING
        /* E: real discard limits (Win10+). The design doc proposed fixed
         * DISC-GRAN=512 / DISC-MAX=2147483136 -- fabricated; use actual limits. */
        {
            STORAGE_LB_PROVISIONING_DESCRIPTOR lb;
            if (query(h, StorageDeviceLBProvisioningProperty, &lb, sizeof(lb)) >= sizeof(lb)) {
                uint64_t lbs = d->logsec ? d->logsec : 512;
                if (lb.OptimalUnmapGranularity)
                    d->discgran = (uint32_t) (lb.OptimalUnmapGranularity * lbs);
                if (lb.MaxUnmapLbaCount)
                    d->discmax = (uint32_t) ((uint64_t) lb.MaxUnmapLbaCount * lbs);
                d->disczero = lb.ThinProvisioningReadZeros ? 1 : 0;
            }
        }
        #endif
        switch ((int) (sd ? sd->BusType : BusTypeUnknown)) {   /* HCTL only where meaningful */
    case BusTypeScsi: case BusTypeSas: case BusTypeSata: case BusTypeAta:
    case BusTypeiScsi: case BusTypeFibre: case BusTypeUsb:
        if (DeviceIoControl(h, IOCTL_SCSI_GET_ADDRESS, NULL, 0, &sa, sizeof(sa), &got, NULL))
            snprintf(d->hctl, sizeof(d->hctl), "%u:%u:%u:%u",
                sa.PortNumber, sa.PathId, sa.TargetId, sa.Lun);
        break;
    default: break;
    }
        if (d->rm == 1 &&
            !DeviceIoControl(h, IOCTL_STORAGE_CHECK_VERIFY, NULL, 0, NULL, 0, &got, NULL) &&
            GetLastError() == ERROR_NOT_READY)
            snprintf(d->state, sizeof(d->state), "offline");
        if (DeviceIoControl(h, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0, &got, NULL))
            d->ro = 0;
        else if (GetLastError() == ERROR_WRITE_PROTECT)
                    d->ro = 1;                   /* прочее (ACCESS_DENIED и т.п.) — неизвестно */
        query_wwn(h, d->wwn, sizeof(d->wwn));
        query_security(h, d);

        TR(SCAN, "disk %lu: size=%llu tran=%s rota=%d ro=%d rm=%d read_ok=%d",
           (unsigned long) d->disknum, (unsigned long long) d->size,
           d->tran, d->rota, d->ro, d->rm, d->read_ok);
        add_partitions(L, d, h);
		/* A: superfloppy / filesystem on the whole disk (no partition table) */
		if (d->read_ok && d->nchild == 0 && d->size >= 4096)
			w32_probe_fs(h, 0, d->size, d->logsec,
				     d->fstype, sizeof(d->fstype), d->fsver, sizeof(d->fsver),
				     d->label, sizeof(d->label), d->uuid, sizeof(d->uuid));
        d->h = h;   /* cached for fallback probes; closed in w32_list_free */
    }
    free(list);
}

/* ---------------- тома Windows ---------------- */
typedef struct {
    char path[300], shortname[160], fs[48], label[160], uuid[80];
    char mp[2048];
    uint64_t size, avail;
    DISK_EXTENT *ext;
    DWORD next;
    int mounted;
} vol_t;

static void vol_extents(HANDLE h, vol_t *v)
{
    DWORD cap = 8, got = 0;
    v->next = 0;
    for (;;) {
        DWORD sz = (DWORD)(sizeof(VOLUME_DISK_EXTENTS) + (cap - 1) * sizeof(DISK_EXTENT));
        VOLUME_DISK_EXTENTS *vde = (VOLUME_DISK_EXTENTS *) calloc(1, sz);
        DWORD err, need = 0;
        if (!vde) return;
        if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, vde, sz, &got, NULL)
            && vde->NumberOfDiskExtents) {
            v->next = vde->NumberOfDiskExtents;
            v->ext = (DISK_EXTENT *) calloc(v->next, sizeof(DISK_EXTENT));
            if (v->ext) memcpy(v->ext, vde->Extents, v->next * sizeof(DISK_EXTENT));
            else v->next = 0;
            free(vde); return;
        }
        err = GetLastError();
        need = (got >= sizeof(DWORD)) ? vde->NumberOfDiskExtents : 0;
        free(vde);
        if (err == ERROR_MORE_DATA && cap < 4096) { cap = need > cap ? need : cap * 2; continue; }
        return;
    }
}

/* Shared volume->node helpers (dedup of the former twin blocks). */
static void vol_fs_stats(w32_dev_t *d, const vol_t *v)
{
	d->fssize = v->size; d->fsavail = v->avail;
	if (v->size) {
		d->fsused = v->size - v->avail;
		d->fsuse  = (int)((d->fsused * 100ULL) / v->size);
	}
}
static w32_dev_t *vol_node(w32_list_t *L, const vol_t *v, const char *type)
{
	w32_dev_t *r = dev_new(L, W32_VOL);
	if (!r) return NULL;
	snprintf(r->name, sizeof(r->name), "%s", v->shortname);
	snprintf(r->path, sizeof(r->path), "%s", v->path);
	snprintf(r->type, sizeof(r->type), "%s", type);
	snprintf(r->fstype, sizeof(r->fstype), "%s", v->fs);
	snprintf(r->label, sizeof(r->label), "%s", v->label);
	snprintf(r->uuid, sizeof(r->uuid), "%s", v->uuid);
	snprintf(r->mountpoints, sizeof(r->mountpoints), "%s", v->mp);
	vol_fs_stats(r, v);
	return r;
}
/* A: raw-probe fallback for areas Windows cannot identify (superfloppy disks,
 * volumes on unpartitioned space). Windows data always wins; the probe only
 * fills the gaps. Optional libblkid (WITH_BLKID) is the second stage. */
/* A: raw-probe fallback for areas Windows cannot identify; Windows data wins.
 * Uses the cached disk handle (no second CreateFile per volume). */
static void vol_probe_fallback(w32_dev_t *node, w32_dev_t *disk, uint64_t off, uint64_t len)
{
    char fs[48], fv[16], lb[160], id[80];
    if (!node || !disk || node->fstype[0] || !disk->read_ok || len < 4096) return;
    if (!disk->h || disk->h == INVALID_HANDLE_VALUE) return;
    w32_probe_fs(disk->h, off, len, disk->logsec, fs, sizeof(fs), fv, sizeof(fv),
        lb, sizeof(lb), id, sizeof(id));
    if (fs[0]) {
        snprintf(node->fstype, sizeof(node->fstype), "%s", fs);
        snprintf(node->fsver, sizeof(node->fsver), "%s", fv);
        if (!node->label[0]) snprintf(node->label, sizeof(node->label), "%s", lb);
        if (!node->uuid[0]) snprintf(node->uuid, sizeof(node->uuid), "%s", id);
        TR(PROBE, "fallback %s off=%llu -> %s", node->name, (unsigned long long) off, fs);
    }
#ifdef WITH_BLKID
    if (!node->fstype[0])
        w32_blkid_probe(disk->path, off, len, node->fstype, sizeof(node->fstype),
            node->fsver, sizeof(node->fsver), node->label, sizeof(node->label),
            node->uuid, sizeof(node->uuid));
#endif
}

static void scan_volumes(w32_list_t *L)
{
    wchar_t vn[MAX_PATH];
    HANDLE f = FindFirstVolumeW(vn, ARRAYSIZE(vn));
    vol_t *vols = NULL; size_t nv = 0, cap = 0, i, e, k;

    if (f == INVALID_HANDLE_VALUE) return;
    do {
        vol_t v; HANDLE h; wchar_t op[MAX_PATH];
        wchar_t wl[160] = {0}, wf[48] = {0};
        DWORD serial = 0, mc = 0, fl = 0;
        wchar_t paths[4096];
        memset(&v, 0, sizeof(v));

        wcsncpy(op, vn, MAX_PATH - 1);
        op[MAX_PATH - 1] = L'\0';
        size_t l = wcslen(op);
        if (l && op[l-1] == L'\\') op[l-1] = 0;
        if (!wcsncmp(op, L"\\\\?\\", 4)) op[2] = L'.';
        w2u(op, v.path, sizeof(v.path));
        const char *bs = strrchr(v.path, '\\');
        snprintf(v.shortname, sizeof(v.shortname), "%.159s", bs ? bs + 1 : v.path);

        {
        	wchar_t *pn = paths; DWORD need = 0; int ok;
        	paths[0] = 0;
        	ok = GetVolumePathNamesForVolumeNameW(vn, pn, ARRAYSIZE(paths), &need);
        	if (!ok && GetLastError() == ERROR_MORE_DATA && need > ARRAYSIZE(paths)) {
        		wchar_t *big = (wchar_t *) malloc((size_t) need * sizeof(wchar_t));
        		if (big) { pn = big; ok = GetVolumePathNamesForVolumeNameW(vn, pn, need, &need); }
        	}
        	if (ok) for (wchar_t *p = pn; *p; p += wcslen(p) + 1) {
        		char u[MAX_PATH];
        		w2u(p, u, sizeof(u));
        		if (v.mp[0]) strncat(v.mp, "\n", sizeof(v.mp) - strlen(v.mp) - 1);
        		strncat(v.mp, u, sizeof(v.mp) - strlen(v.mp) - 1);
        		v.mounted = 1;
        	}
        	if (pn != paths) free(pn);
        }
        if (GetVolumeInformationW(vn, wl, ARRAYSIZE(wl), &serial, &mc, &fl, wf, ARRAYSIZE(wf))) {
            w2u(wf, v.fs, sizeof(v.fs));
            w2u(wl, v.label, sizeof(v.label));
            if (serial) snprintf(v.uuid, sizeof(v.uuid), "%04X-%04X",
                                 (unsigned) (serial >> 16), (unsigned) (serial & 0xffff));
            for (char *c = v.fs; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
        }
        /* size/avail independent of mountpoint enumeration success */
        {
            ULARGE_INTEGER fa, tb, tf;
            if (GetDiskFreeSpaceExW(vn, &fa, &tb, &tf)) {
                v.size = tb.QuadPart; v.avail = fa.QuadPart; v.mounted = 1;
            }
        }
        h = CreateFileW(op, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) { vol_extents(h, &v); CloseHandle(h); }

        if (nv == cap) {
        	size_t nc = cap ? cap * 2 : 16;
        	vol_t *nvols = (vol_t *) realloc(vols, nc * sizeof(*vols));
        	if (!nvols) {
        		for (i = 0; i < nv; i++) free(vols[i].ext);
        		free(vols);
        		FindVolumeClose(f);
        		return;
        	}
        	vols = nvols; cap = nc;
        }
        TR(VOL, "vol %s fs=%s size=%llu extents=%lu mp=%s",
           v.shortname, v.fs[0] ? v.fs : "(none)",
           (unsigned long long) v.size, (unsigned long) v.next,
           v.mp[0] ? v.mp : "(none)");
        vols[nv++] = v;
    } while (FindNextVolumeW(f, vn, ARRAYSIZE(vn)));
    FindVolumeClose(f);

    /* привязка томов к разделам/дискам */
    for (i = 0; i < nv; i++) {
        vol_t *v = &vols[i];
        w32_dev_t *target[256]; size_t nt = 0;
        if (v->next > 256) warnx("%s: extent list truncated to 256", v->shortname);
        int whole = 0;

        for (e = 0; e < v->next && nt < 256; e++) {
            uint64_t off = (uint64_t) v->ext[e].StartingOffset.QuadPart;
            w32_dev_t *hit = NULL;
            for (k = 0; k < L->n; k++) {
                w32_dev_t *c = L->v[k];
                if (c->kind != W32_PART || c->disknum != v->ext[e].DiskNumber) continue;
                if (off >= c->pstart && off < c->pstart + c->plen) { hit = c; break; }
            }
            if (!hit) {
                w32_dev_t *d = find_disk(L, v->ext[e].DiskNumber);
                if (d && d->nchild == 0 && off == 0) { hit = d; whole = 1; }
            }
            if (hit) target[nt++] = hit;
        }

        if (nt == 0 && v->next >= 1) {
        	/* volume on unpartitioned area: keep as disk child */
        	w32_dev_t *d0 = find_disk(L, v->ext[0].DiskNumber);
        	if (d0) {
        		w32_dev_t *r = vol_node(L, v, v->next > 1 ? "raid" : "part");
        		if (r) {
        			for (e = 0; e < v->next; e++) {
        				w32_dev_t *pd = find_disk(L, v->ext[e].DiskNumber);
        				if (pd) { w32_link(pd, r); r->size += (uint64_t) v->ext[e].ExtentLength.QuadPart; }
        			}
        			if (v->size) r->size = v->size;
					/* A: Windows gave no FS for this extent -> raw probe */
					if (v->next == 1)
						vol_probe_fallback(r, d0,
							(uint64_t) v->ext[0].StartingOffset.QuadPart,
							(uint64_t) v->ext[0].ExtentLength.QuadPart);
        		}
        	}
        	continue;
        }
        TR(VOL, "bind %s: targets=%llu extents=%lu",
            v->shortname, (unsigned long long) nt, (unsigned long) v->next);
        if (nt == 1 && v->next <= 1) {
        	/* single-extent volume: merge properties into partition row */
        	w32_dev_t *t = target[0];
        	/* A: Windows names win, but an empty name must not erase the probe */
        	if (v->fs[0])    snprintf(t->fstype, sizeof(t->fstype), "%s", v->fs);
        	if (v->label[0]) snprintf(t->label,  sizeof(t->label),  "%s", v->label);
        	if (!t->uuid[0] && v->uuid[0])   /* raw probe (NTFS 16-hex) wins over serial */
        		snprintf(t->uuid, sizeof(t->uuid), "%s", v->uuid);
        	snprintf(t->mountpoints, sizeof(t->mountpoints), "%s", v->mp);
        	snprintf(t->path, sizeof(t->path), "%s", v->path);
        	vol_fs_stats(t, v);
        	/* A: fill the gaps from the raw superblock (single extent only) */
        	if (v->next == 1)
        		vol_probe_fallback(t, find_disk(L, v->ext[0].DiskNumber),
        			(uint64_t) v->ext[0].StartingOffset.QuadPart,
        			(uint64_t) v->ext[0].ExtentLength.QuadPart);
        	if (whole && t->kind == W32_DISK) snprintf(t->type, sizeof(t->type), "disk");
        } else if (nt) {
        	/* multi-extent: LDM / Storage Spaces / software RAID */
        	w32_dev_t *r = vol_node(L, v, "raid");
        	if (!r) continue;
        	for (e = 0; e < v->next; e++) r->size += (uint64_t) v->ext[e].ExtentLength.QuadPart;
        	if (v->size) r->size = v->size;
        	for (e = 0; e < nt; e++) {
        		w32_link(target[e], r);
        		if (!target[e]->fstype[0])
        			snprintf(target[e]->fstype, sizeof(target[e]->fstype), "ldm_member");
        	}
        }
        }
    for (i = 0; i < nv; i++) free(vols[i].ext);
    free(vols);
}

/* ---------------- Storage Spaces через WMI ---------------- */
#ifdef WITH_WMI
static size_t assoc_nums(IWbemServices *svc, const wchar_t *path,
                         const wchar_t *cls, const wchar_t *prop, DWORD *out, size_t max)
{
    wchar_t q[1200];
    BSTR wql = SysAllocString(L"WQL"), qs;
    IEnumWbemClassObject *en = NULL;
    IWbemClassObject *ob = NULL;
    ULONG ret = 0;
    size_t n = 0;

    _snwprintf(q, ARRAYSIZE(q), L"ASSOCIATORS OF {%s} WHERE ResultClass = %s", path, cls);
    q[ARRAYSIZE(q)-1] = 0;
    qs = SysAllocString(q);
    if (SUCCEEDED(IWbemServices_ExecQuery(svc, wql, qs,
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en)) && en) {
        while (n < max &&
               SUCCEEDED(IEnumWbemClassObject_Next(en, 30000, 1, &ob, &ret)) && ret == 1 && ob) {
            VARIANT v, t;
            VariantInit(&v); VariantInit(&t);
            if (SUCCEEDED(IWbemClassObject_Get(ob, prop, 0, &v, NULL, NULL)) &&
                SUCCEEDED(VariantChangeType(&t, &v, 0, VT_BSTR)) && t.bstrVal)
                {
                    const wchar_t *s = t.bstrVal;
                    int digits = *s != L'\0';
                    for (; *s; s++) if (*s < L'0' || *s > L'9') { digits = 0; break; }
                    if (digits) {
                        wchar_t *ep = NULL;
                        unsigned long num = wcstoul(t.bstrVal, &ep, 10);
                        if (ep && !*ep) out[n++] = (DWORD) num;
                    }
                }
            VariantClear(&v); VariantClear(&t);
            IWbemClassObject_Release(ob);
            ob = NULL;
        }
        IEnumWbemClassObject_Release(en);
    }
    SysFreeString(qs); SysFreeString(wql);
    return n;
}

/* NVMe/USB serial & model are often empty in STORAGE_DEVICE_DESCRIPTOR;
 * MSFT_PhysicalDisk provides them reliably. Fills only empty fields. */
static void wmi_fill_serial_model(IWbemServices *svc, w32_list_t *L)
{
    BSTR wql = SysAllocString(L"WQL");
    BSTR qs = SysAllocString(L"SELECT DeviceId, SerialNumber, Model FROM MSFT_PhysicalDisk");
    IEnumWbemClassObject *en = NULL; IWbemClassObject *ob = NULL; ULONG ret = 0;
    ULONGLONG deadline = GetTickCount64() + 4000;
    if (SUCCEEDED(IWbemServices_ExecQuery(svc, wql, qs,
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en)) && en) {
        while (GetTickCount64() < deadline &&
                   SUCCEEDED(IEnumWbemClassObject_Next(en, 2000, 1, &ob, &ret)) && ret == 1 && ob) {
            VARIANT vid, vs, vm;
            VariantInit(&vid); VariantInit(&vs); VariantInit(&vm);
            if (SUCCEEDED(IWbemClassObject_Get(ob, L"DeviceId", 0, &vid, NULL, NULL)) &&
                    vid.vt == VT_BSTR && vid.bstrVal) {
                w32_dev_t *d = find_disk(L, (DWORD) wcstoul(vid.bstrVal, NULL, 10));
                if (d) {
                    if (!d->serial[0] &&
                            SUCCEEDED(IWbemClassObject_Get(ob, L"SerialNumber", 0, &vs, NULL, NULL)) &&
                            vs.vt == VT_BSTR) w2u(vs.bstrVal, d->serial, sizeof(d->serial));
                    if (!d->model[0] &&
                            SUCCEEDED(IWbemClassObject_Get(ob, L"Model", 0, &vm, NULL, NULL)) &&
                            vm.vt == VT_BSTR) w2u(vm.bstrVal, d->model, sizeof(d->model));
                }
            }
            VariantClear(&vid); VariantClear(&vs); VariantClear(&vm);
            IWbemClassObject_Release(ob); ob = NULL;
        }
        IEnumWbemClassObject_Release(en);
    }
    SysFreeString(qs); SysFreeString(wql);
}
static void scan_spaces(w32_list_t *L)
{
    IWbemLocator *loc = NULL;
    IWbemServices *svc = NULL;
    IEnumWbemClassObject *en = NULL;
    IWbemClassObject *ob = NULL;
    BSTR ns, wql, qs;
    ULONG ret = 0;
        ULONGLONG deadline = GetTickCount64() + 8000;   /* total WMI budget, not per-object */
HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int uninit = SUCCEEDED(hr) && hr != RPC_E_CHANGED_MODE;  /* balance S_OK and S_FALSE */

    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return;
    if (FAILED(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWbemLocator, (void **) &loc)) || !loc)
        goto done;
    ns = SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage");
    hr = IWbemLocator_ConnectServer(loc, ns, NULL, NULL, NULL, 0, NULL, NULL, &svc);
    SysFreeString(ns);
    if (FAILED(hr) || !svc) goto done;
    CoSetProxyBlanket((IUnknown *) svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    wmi_fill_serial_model(svc, L);

    wql = SysAllocString(L"WQL");
    qs  = SysAllocString(L"SELECT __PATH FROM MSFT_VirtualDisk");
    if (SUCCEEDED(IWbemServices_ExecQuery(svc, wql, qs,
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en)) && en) {
        while (GetTickCount64() < deadline &&
               SUCCEEDED(IEnumWbemClassObject_Next(en, 2000, 1, &ob, &ret)) && ret == 1 && ob) {
            VARIANT v; DWORD dn[1], members[64];
            size_t nm, i;
            VariantInit(&v);
            if (SUCCEEDED(IWbemClassObject_Get(ob, L"__PATH", 0, &v, NULL, NULL)) &&
                v.vt == VT_BSTR && v.bstrVal) {
                if (assoc_nums(svc, v.bstrVal, L"MSFT_Disk", L"Number", dn, 1) == 1) {
                    w32_dev_t *vd = find_disk(L, dn[0]);
                    if (vd) {
                        snprintf(vd->type, sizeof(vd->type), "lvm");
                        snprintf(vd->tran, sizeof(vd->tran), "spaces");
                        nm = assoc_nums(svc, v.bstrVal, L"MSFT_PhysicalDisk",
                                        L"DeviceId", members, 64);
                        TR(WMI, "vdisk->disk %lu members=%llu",
                        (unsigned long) dn[0], (unsigned long long) nm);
                        for (i = 0; i < nm; i++) {
                            w32_dev_t *pd = find_disk(L, members[i]);
                            if (!pd || pd == vd) continue;
                            w32_link(pd, vd);
                            if (!pd->fstype[0])
                                snprintf(pd->fstype, sizeof(pd->fstype), "spaces_member");
                        }
                    }
                }
            }
            VariantClear(&v);
            IWbemClassObject_Release(ob);
            ob = NULL;
        }
        IEnumWbemClassObject_Release(en);
    }
    SysFreeString(qs); SysFreeString(wql);
done:
    if (svc) IWbemServices_Release(svc);
    if (loc) IWbemLocator_Release(loc);
    if (uninit) CoUninitialize();
}
#endif

int w32_scan(w32_list_t *out, int use_wmi)
{
	memset(out, 0, sizeof(*out));
	memset(g_disk_idx, 0, sizeof(g_disk_idx));
	scan_disks(out);
	scan_volumes(out);
#ifdef WITH_WMI
	if (use_wmi) scan_spaces(out);
#else
	(void) use_wmi;
#endif
	w32_probe_cleanup();
	return out->n ? 0 : -1;
}
