/* Полностью нативный сканер: CfgMgr32 + IOCTL_STORAGE/DISK/VOLUME + Volume API
   + WMI Storage Management API для Storage Spaces. Заменяет devtree.c/mnt.c/properties.c. */
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <ntddscsi.h>
#include <cfgmgr32.h>
#ifdef WITH_WMI
# include <wbemidl.h>
# include <oleauto.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "w32_lsblk.h"
#include "w32_trace.h"

/* Проверено по ntddstor.h (SDK): AccessAlignment=6, SeekPenalty=7, Trim=8.
 * НЕ переставлять: аудит с предложением 6/7/8 был ошибочным. */
#define P_SEEK   7
#define P_TRIM   8
#define P_ALIGN  6
#define BUS_SPACES 16
_Static_assert(P_SEEK  == StorageDeviceSeekPenaltyProperty,  "SeekPenalty id drift");
_Static_assert(P_TRIM  == StorageDeviceTrimProperty,         "Trim id drift");
_Static_assert(P_ALIGN == StorageAccessAlignmentProperty,    "Alignment id drift");
_Static_assert(BUS_SPACES == BusTypeSpaces,                  "BusTypeSpaces drift");

typedef struct { DWORD Version, Size; BOOLEAN IncursSeekPenalty; } q_seek_t;
typedef struct { DWORD Version, Size; BOOLEAN TrimEnabled; }       q_trim_t;
typedef struct { DWORD Version, Size, BytesPerLogicalSector,
                 BytesPerPhysicalSector, BytesOffsetForSectorAlignment; } q_align_t;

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
    if (w) WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int) n, NULL, NULL);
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
    for (i = 0; i < l->n; i++) { free(l->v[i]->parent); free(l->v[i]->child); free(l->v[i]); }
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
            pi->Mbr.PartitionType == PARTITION_ENTRY_UNUSED) continue;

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
            if (!memcmp(&pi->Gpt.PartitionType, "\x28\x73\x2a\xc1\x1f\xf8\xd2\x11\xba\x4b\x00\xa0\xc9\x3e\xc9\x3b", 16))
                snprintf(p->parttypename, sizeof(p->parttypename), "EFI System");
        } else if (pi->PartitionStyle == PARTITION_STYLE_MBR) {
            snprintf(p->parttype, sizeof(p->parttype), "0x%02x", pi->Mbr.PartitionType);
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
        STORAGE_DEVICE_DESCRIPTOR *sd;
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
                prop[sizeof(prop) - 1] = 0;      /* страховка конца буфера */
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
        if (query(h, P_SEEK, &seek, sizeof(seek))) d->rota = seek.IncursSeekPenalty ? 1 : 0;
        if (query(h, P_TRIM, &trm, sizeof(trm)))
            d->discgran = trm.TrimEnabled ? d->logsec : 0;
        /* discmax: реальный максимум Windows не предоставляет — не выдумываем */
        if (query(h, P_ALIGN, &al, sizeof(al))) {
            if (al.BytesPerLogicalSector)  { d->logsec = al.BytesPerLogicalSector; d->minio = d->logsec; }
            if (al.BytesPerPhysicalSector) d->physec = al.BytesPerPhysicalSector;
            d->discaln = al.BytesOffsetForSectorAlignment;
        }
        if (DeviceIoControl(h, IOCTL_SCSI_GET_ADDRESS, NULL, 0, &sa, sizeof(sa), &got, NULL))
            snprintf(d->hctl, sizeof(d->hctl), "%u:%u:%u:%u",
                     sa.PortNumber, sa.PathId, sa.TargetId, sa.Lun);
        if (DeviceIoControl(h, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0, &got, NULL))
            d->ro = 0;
        else if (GetLastError() == ERROR_WRITE_PROTECT)
            d->ro = 1;                   /* прочее (ACCESS_DENIED и т.п.) — неизвестно */

        TR(SCAN, "disk %lu: size=%llu tran=%s rota=%d ro=%d rm=%d read_ok=%d",
           (unsigned long) d->disknum, (unsigned long long) d->size,
           d->tran, d->rota, d->ro, d->rm, d->read_ok);
        add_partitions(L, d, h);
        CloseHandle(h);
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
        DWORD err, need;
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

static void scan_volumes(w32_list_t *L)
{
    wchar_t vn[MAX_PATH];
    HANDLE f = FindFirstVolumeW(vn, ARRAYSIZE(vn));
    vol_t *vols = NULL; size_t nv = 0, cap = 0, i, e, k;

    if (f == INVALID_HANDLE_VALUE) return;
    do {
        vol_t v; HANDLE h; wchar_t op[MAX_PATH];
        wchar_t wl[160] = {0}, wf[48] = {0};
        DWORD serial = 0, mc = 0, fl = 0, rl = 0;
        wchar_t paths[4096];
        memset(&v, 0, sizeof(v));

        wcsncpy(op, vn, MAX_PATH - 1);
        op[MAX_PATH - 1] = L'\0';
        size_t l = wcslen(op);
        if (l && op[l-1] == L'\\') op[l-1] = 0;
        if (!wcsncmp(op, L"\\\\?\\", 4)) op[2] = L'.';
        w2u(op, v.path, sizeof(v.path));
        const char *bs = strrchr(v.path, '\\');
        snprintf(v.shortname, sizeof(v.shortname), "%s", bs ? bs + 1 : v.path);

        if (GetVolumePathNamesForVolumeNameW(vn, paths, ARRAYSIZE(paths), &rl)) {
            for (wchar_t *p = paths; *p; p += wcslen(p) + 1) {
                char u[MAX_PATH];
                w2u(p, u, sizeof(u));
                if (v.mp[0]) strncat(v.mp, "\n", sizeof(v.mp) - strlen(v.mp) - 1);
                strncat(v.mp, u, sizeof(v.mp) - strlen(v.mp) - 1);
                v.mounted = 1;
            }
        }
        if (GetVolumeInformationW(vn, wl, ARRAYSIZE(wl), &serial, &mc, &fl, wf, ARRAYSIZE(wf))) {
            w2u(wf, v.fs, sizeof(v.fs));
            w2u(wl, v.label, sizeof(v.label));
            if (serial) snprintf(v.uuid, sizeof(v.uuid), "%04X-%04X",
                                 (unsigned) (serial >> 16), (unsigned) (serial & 0xffff));
            for (char *c = v.fs; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
        }
        if (v.mounted) {
            ULARGE_INTEGER fa, tb, tf;
            if (GetDiskFreeSpaceExW(vn, &fa, &tb, &tf)) { v.size = tb.QuadPart; v.avail = fa.QuadPart; }
        }
        h = CreateFileW(op, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) { vol_extents(h, &v); CloseHandle(h); }

        if (nv == cap) {
            cap = cap ? cap * 2 : 16;
            vols = (vol_t *) realloc(vols, cap * sizeof(*vols));
            if (!vols) { FindVolumeClose(f); return; }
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
        w32_dev_t *target[64]; size_t nt = 0;
        int whole = 0;

        for (e = 0; e < v->next && nt < 64; e++) {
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
            /* том на неразмеченной области диска: не теряем — дочерний узел диска */
            w32_dev_t *d0 = find_disk(L, v->ext[0].DiskNumber);
            if (d0) {
                w32_dev_t *r = dev_new(L, W32_VOL);
                if (r) {
                    snprintf(r->name, sizeof(r->name), "%s", v->shortname);
                    snprintf(r->path, sizeof(r->path), "%s", v->path);
                    snprintf(r->type, sizeof(r->type), v->next > 1 ? "raid" : "part");
                    snprintf(r->fstype, sizeof(r->fstype), "%s", v->fs);
                    snprintf(r->label,  sizeof(r->label),  "%s", v->label);
                    snprintf(r->uuid,   sizeof(r->uuid),   "%s", v->uuid);
                    snprintf(r->mountpoints, sizeof(r->mountpoints), "%s", v->mp);
                    r->fssize = v->size; r->fsavail = v->avail;
                    if (v->size) {
                        r->fsused = v->size - v->avail;
                        r->fsuse  = (int)((r->fsused * 100ULL) / v->size);
                    }
                    for (e = 0; e < v->next; e++) {
                        w32_dev_t *pd = find_disk(L, v->ext[e].DiskNumber);
                        if (pd) { w32_link(pd, r); r->size += (uint64_t) v->ext[e].ExtentLength.QuadPart; }
                    }
                    if (v->size) r->size = v->size;
                }
            }
            continue;
        }
        TR(VOL, "bind %s: targets=%zu extents=%lu",
           v->shortname, nt, (unsigned long) v->next);
        if (nt == 1 && (v->next <= 1)) {
            /* обычный том целиком на разделе (или superfloppy) — свойства в строку раздела */
            w32_dev_t *t = target[0];
            snprintf(t->fstype, sizeof(t->fstype), "%s", v->fs);
            snprintf(t->label,  sizeof(t->label),  "%s", v->label);
            if (!t->uuid[0] && v->uuid[0])   /* сырой проб (NTFS 16-hex) приоритетнее serial */
                snprintf(t->uuid, sizeof(t->uuid), "%s", v->uuid);
            snprintf(t->mountpoints, sizeof(t->mountpoints), "%s", v->mp);
            snprintf(t->path, sizeof(t->path), "%s", v->path);
            t->fssize = v->size; t->fsavail = v->avail;
            if (v->size) {
                t->fsused = v->size - v->avail;
                t->fsuse  = (int)((t->fsused * 100ULL) / v->size);
            }
            if (whole && t->kind == W32_DISK) snprintf(t->type, sizeof(t->type), "disk");
        } else if (nt) {
            /* многоэкстентный том: LDM / Storage Spaces / программный RAID */
            w32_dev_t *r = dev_new(L, W32_VOL);
            if (!r) continue;
            snprintf(r->name, sizeof(r->name), "%s", v->shortname);
            snprintf(r->path, sizeof(r->path), "%s", v->path);
            snprintf(r->type, sizeof(r->type), "raid");
            snprintf(r->fstype, sizeof(r->fstype), "%s", v->fs);
            snprintf(r->label,  sizeof(r->label),  "%s", v->label);
            snprintf(r->uuid,   sizeof(r->uuid),   "%s", v->uuid);
            snprintf(r->mountpoints, sizeof(r->mountpoints), "%s", v->mp);
            r->fssize = v->size; r->fsavail = v->avail;
            if (v->size) {
                r->fsused = v->size - v->avail;
                r->fsuse  = (int)((r->fsused * 100ULL) / v->size);
            }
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
                        unsigned long v = wcstoul(t.bstrVal, &ep, 10);
                        if (ep && !*ep) out[n++] = (DWORD) v;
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

static void scan_spaces(w32_list_t *L)
{
    IWbemLocator *loc = NULL;
    IWbemServices *svc = NULL;
    IEnumWbemClassObject *en = NULL;
    IWbemClassObject *ob = NULL;
    BSTR ns, wql, qs;
    ULONG ret = 0;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int uninit = (hr == S_OK);   /* S_FALSE: COM уже инициализирован — не трогаем */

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

    wql = SysAllocString(L"WQL");
    qs  = SysAllocString(L"SELECT __PATH FROM MSFT_VirtualDisk");
    if (SUCCEEDED(IWbemServices_ExecQuery(svc, wql, qs,
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en)) && en) {
        while (SUCCEEDED(IEnumWbemClassObject_Next(en, 30000, 1, &ob, &ret)) && ret == 1 && ob) {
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
                        TR(WMI, "vdisk->disk %lu members=%zu",
                           (unsigned long) dn[0], nm);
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
    scan_disks(out);
    scan_volumes(out);
#ifdef WITH_WMI
    if (use_wmi) scan_spaces(out);
#else
    (void) use_wmi;
#endif
    return out->n ? 0 : -1;
}
