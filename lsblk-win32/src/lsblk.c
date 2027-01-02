/* Нативный фронтенд lsblk: ключи и колонки совместимы с util-linux lsblk,
   рендер (дерево/JSON/pairs/raw/export/wrap/цвета/фильтры) — upstream libsmartcols. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <getopt.h>
#include <libsmartcols.h>
#include "c.h"
#include "nls.h"
#include "strutils.h"
#include "colors.h"
#include "w32_lsblk.h"
#include "w32_trace.h"

enum {
    COL_NAME, COL_KNAME, COL_PATH, COL_MAJMIN, COL_MAJ, COL_MIN, COL_TYPE, COL_SIZE,
    COL_FSTYPE, COL_FSVER, COL_LABEL, COL_UUID, COL_PARTUUID, COL_PARTLABEL,
    COL_PARTTYPE, COL_PARTTYPENAME, COL_PARTN, COL_PARTFLAGS, COL_START,
    COL_PTTYPE, COL_PTUUID, COL_MOUNTPOINT, COL_MOUNTPOINTS, COL_FSROOTS,
    COL_FSAVAIL, COL_FSSIZE, COL_FSUSED, COL_FSUSEPERC,
    COL_RO, COL_RM, COL_HOTPLUG, COL_ROTA, COL_MODEL, COL_SERIAL, COL_VENDOR,
    COL_REV, COL_TRAN, COL_HCTL, COL_STATE, COL_WWN,
    COL_LOGSEC, COL_PHYSEC, COL_MINIO, COL_OPTIO,
    COL_DISCALN, COL_DISCGRAN, COL_DISCMAX, COL_DISCZERO,
    COL_RA, COL_RQSIZE, COL_SCHED, COL_WSAME, COL_ZONED, COL_DAX, COL_MQ, COL_RAND,
    COL_OWNER, COL_GROUP, COL_MODE,
    NCOLS
};

struct colinfo { const char *name; double whint; int flags; int json; int dtype; const char *help; };
#define R SCOLS_FL_RIGHT
#define W SCOLS_FL_WRAP
#define S SCOLS_JSON_STRING
#define N SCOLS_JSON_NUMBER
#define B SCOLS_JSON_BOOLEAN
#define DS SCOLS_DATA_STRING
#define DU SCOLS_DATA_U64
#define DB SCOLS_DATA_BOOLEAN

static const struct colinfo infos[NCOLS] = {
 [COL_NAME]        = {"NAME",         0.25, 0, S, DS, "device name"},
 [COL_KNAME]       = {"KNAME",        0.25, 0, S, DS, "internal kernel device name"},
 [COL_PATH]        = {"PATH",         0.25, 0, S, DS, "path to the device node"},
 [COL_MAJMIN]      = {"MAJ:MIN",      6,    0, S, DS, "major:minor device number"},
 [COL_MAJ]         = {"MAJ",          3,    R, N, DU, "major device number"},
 [COL_MIN]         = {"MIN",          3,    R, N, DU, "minor device number"},
 [COL_TYPE]        = {"TYPE",         4,    0, S, DS, "device type"},
 [COL_SIZE]        = {"SIZE",         5,    R, S, DU, "size of the device"},
 [COL_FSTYPE]      = {"FSTYPE",       8,    0, S, DS, "filesystem type"},
 [COL_FSVER]       = {"FSVER",        5,    0, S, DS, "filesystem version"},
 [COL_LABEL]       = {"LABEL",        8,    0, S, DS, "filesystem LABEL"},
 [COL_UUID]        = {"UUID",         16,   0, S, DS, "filesystem UUID"},
 [COL_PARTUUID]    = {"PARTUUID",     16,   0, S, DS, "partition UUID"},
 [COL_PARTLABEL]   = {"PARTLABEL",    8,    0, S, DS, "partition LABEL"},
 [COL_PARTTYPE]    = {"PARTTYPE",     16,   0, S, DS, "partition type code or UUID"},
 [COL_PARTTYPENAME]= {"PARTTYPENAME", 8,    0, S, DS, "partition type name"},
 [COL_PARTN]       = {"PARTN",        2,    R, N, DU, "partition number"},
 [COL_PARTFLAGS]   = {"PARTFLAGS",    5,    R, S, DS, "partition flags"},
 [COL_START]       = {"START",        6,    R, N, DU, "start sector"},
 [COL_PTTYPE]      = {"PTTYPE",       5,    0, S, DS, "partition table type"},
 [COL_PTUUID]      = {"PTUUID",       16,   0, S, DS, "partition table id"},
 [COL_MOUNTPOINT]  = {"MOUNTPOINT",   8,    0, S, DS, "first mountpoint"},
 [COL_MOUNTPOINTS] = {"MOUNTPOINTS",  10,   W, SCOLS_JSON_ARRAY_STRING, DS, "all mountpoints"},
 [COL_FSROOTS]     = {"FSROOTS",      8,    W, SCOLS_JSON_ARRAY_STRING, DS, "(not supported on Windows)"},
 [COL_FSAVAIL]     = {"FSAVAIL",      6,    R, S, DU, "available space"},
 [COL_FSSIZE]      = {"FSSIZE",       6,    R, S, DU, "filesystem size"},
 [COL_FSUSED]      = {"FSUSED",       6,    R, S, DU, "used space"},
 [COL_FSUSEPERC]   = {"FSUSE%",       4,    R, S, DS, "filesystem use percentage"},
 [COL_RO]          = {"RO",           2,    R, B, DB, "read-only device"},
 [COL_RM]          = {"RM",           2,    R, B, DB, "removable device"},
 [COL_HOTPLUG]     = {"HOTPLUG",      3,    R, B, DB, "removable or hotplug device"},
 [COL_ROTA]        = {"ROTA",         3,    R, B, DB, "rotational device"},
 [COL_MODEL]       = {"MODEL",        10,   0, S, DS, "device identifier"},
 [COL_SERIAL]      = {"SERIAL",       10,   0, S, DS, "disk serial number"},
 [COL_VENDOR]      = {"VENDOR",       8,    0, S, DS, "device vendor"},
 [COL_REV]         = {"REV",          4,    0, S, DS, "device revision"},
 [COL_TRAN]        = {"TRAN",         6,    0, S, DS, "device transport type"},
 [COL_HCTL]        = {"HCTL",         8,    0, S, DS, "Host:Channel:Target:Lun"},
 [COL_STATE]       = {"STATE",        5,    0, S, DS, "state of the device"},
 [COL_WWN]         = {"WWN",          16,   0, S, DS, "(not supported on Windows)"},
 [COL_LOGSEC]      = {"LOG-SEC",      6,    R, N, DU, "logical sector size"},
 [COL_PHYSEC]      = {"PHY-SEC",      6,    R, N, DU, "physical sector size"},
 [COL_MINIO]       = {"MIN-IO",       6,    R, N, DU, "minimum I/O size"},
 [COL_OPTIO]       = {"OPT-IO",       6,    R, N, DU, "optimal I/O size"},
 [COL_DISCALN]     = {"DISC-ALN",     6,    R, N, DU, "discard alignment offset"},
 [COL_DISCGRAN]    = {"DISC-GRAN",    6,    R, N, DU, "discard granularity"},
 [COL_DISCMAX]     = {"DISC-MAX",     6,    R, N, DU, "discard max bytes"},
 [COL_DISCZERO]    = {"DISC-ZERO",    4,    R, B, DB, "(not supported on Windows)"},
 [COL_RA]          = {"RA",           4,    R, N, DU, "read-ahead"},
 [COL_RQSIZE]      = {"RQ-SIZE",      5,    R, N, DU, "request queue size"},
 [COL_SCHED]       = {"SCHED",        6,    0, S, DS, "(not supported on Windows)"},
 [COL_WSAME]       = {"WSAME",        6,    R, N, DU, "(not supported on Windows)"},
 [COL_ZONED]       = {"ZONED",        6,    0, S, DS, "(not supported on Windows)"},
 [COL_DAX]         = {"DAX",          3,    R, B, DB, "(not supported on Windows)"},
 [COL_MQ]          = {"MQ",           3,    0, S, DS, "(not supported on Windows)"},
 [COL_RAND]        = {"RAND",         3,    R, B, DB, "(not supported on Windows)"},
 [COL_OWNER]       = {"OWNER",        6,    0, S, DS, "(not supported on Windows)"},
 [COL_GROUP]       = {"GROUP",        6,    0, S, DS, "(not supported on Windows)"},
 [COL_MODE]        = {"MODE",         10,   0, S, DS, "(not supported on Windows)"},
};
#undef R
#undef W
#undef S
#undef N
#undef B
#undef DS
#undef DU
#undef DB

static const int defcols[] = {COL_NAME, COL_MAJMIN, COL_RM, COL_SIZE, COL_RO, COL_TYPE, COL_MOUNTPOINTS};
static const int fscols[]  = {COL_NAME, COL_FSTYPE, COL_FSVER, COL_LABEL, COL_UUID,
                              COL_FSAVAIL, COL_FSUSEPERC, COL_MOUNTPOINTS};
static const int topocols[]= {COL_NAME, COL_MINIO, COL_OPTIO, COL_PHYSEC, COL_LOGSEC,
                              COL_ROTA, COL_DISCALN, COL_RA, COL_RQSIZE};
static const int disccols[]= {COL_NAME, COL_DISCALN, COL_DISCGRAN, COL_DISCMAX, COL_DISCZERO};

static struct libscols_table *tb;
static struct libscols_filter *fltr;
static int colmap[NCOLS];
static int tree_id = COL_NAME;
static int o_bytes, o_nodeps, o_inverse, o_merge, o_all, o_noempty, o_list, o_paths;
static int o_scsi, o_nvme, o_virtio;
static int excl[256], incl[256];
static size_t n_excl, n_incl;
static w32_list_t devs;
static int g_nargs;      /* число позиционных аргументов (дедупликация строк) */
static int g_filter;     /* задан --filter: числовым колонкам нужен data_func */

static void setc(struct libscols_line *ln, int id, const char *val)
{
    if (colmap[id] >= 0 && val && *val)
        scols_line_set_data(ln, (size_t) colmap[id], val);
}
/* ---- rawdata: сырые u64 в userdata ячеек (дизайн upstream lsblk) ----
 * Арена чанками: указатели в userdata не инвалидируются, вся память
 * освобождается одним raw_free_all() после печати. Печать (print.c)
 * data_func не использует — отображение остаётся человекочитаемым;
 * фильтры (fetch_holder_data) и сортировка читают сырое значение. */
static uint64_t *raw_chunks[64];
static size_t raw_nchunks, raw_used = 256;

static uint64_t *raw_alloc(void)
{
    if (raw_used == 256) {
        if (raw_nchunks == 64) return NULL;
        raw_chunks[raw_nchunks] = (uint64_t *) malloc(256 * sizeof(uint64_t));
        if (!raw_chunks[raw_nchunks]) return NULL;
        raw_nchunks++; raw_used = 0;
    }
    return raw_chunks[raw_nchunks - 1] + raw_used++;
}
static void raw_free_all(void)
{
    size_t i;
    for (i = 0; i < raw_nchunks; i++) free(raw_chunks[i]);
    raw_nchunks = 0; raw_used = 256;
}
static void set_rawdata_u64(struct libscols_line *ln, int col, uint64_t x)
{
    struct libscols_cell *ce;
    uint64_t *p;
    if (!ln || col < 0) return;
    ce = scols_line_get_cell(ln, (size_t) col);
    p = raw_alloc();
    if (!ce || !p) return;
    *p = x;
    scols_cell_set_userdata(ce, p);
}
static int cmp_u64_cells(struct libscols_cell *a, struct libscols_cell *b, void *data)
{
    uint64_t *x = (uint64_t *) scols_cell_get_userdata(a);
    uint64_t *y = (uint64_t *) scols_cell_get_userdata(b);
    (void) data;
    if (!x && !y) return 0;
    if (!x) return -1;
    if (!y) return 1;
    return (*x > *y) - (*x < *y);
}
static void *get_u64_cell(const struct libscols_column *cl,
                          struct libscols_cell *ce, void *data)
{
    (void) cl; (void) data;
    return scols_cell_get_userdata(ce);
}

static void setnum(struct libscols_line *ln, int id, uint64_t v, int human)
{
    char buf[64];
    if (colmap[id] < 0) return;
    set_rawdata_u64(ln, colmap[id], v);   /* сортировка/фильтры видят байты */
    if (human && !o_bytes) {
        char *s = size_to_human_string(SIZE_SUFFIX_1LETTER, v);
        setc(ln, id, s ? s : "");
        free(s);
    } else {
        snprintf(buf, sizeof(buf), "%llu", (unsigned long long) v);
        setc(ln, id, buf);
    }
}
static void fill(struct libscols_line *ln, const w32_dev_t *d)
{
    char b[128];
    setc(ln, COL_NAME, o_paths ? d->path : d->name);
    setc(ln, COL_KNAME, d->name);
    setc(ln, COL_PATH, d->path);
    snprintf(b, sizeof(b), "%u:%u", d->maj, d->min);      setc(ln, COL_MAJMIN, b);
    snprintf(b, sizeof(b), "%u", d->maj);                 setc(ln, COL_MAJ, b);
    snprintf(b, sizeof(b), "%u", d->min);                 setc(ln, COL_MIN, b);
    setc(ln, COL_TYPE, d->type);
    setc(ln, COL_TRAN, d->tran);
    setc(ln, COL_MODEL, d->model);
    setc(ln, COL_VENDOR, d->vendor);
    setc(ln, COL_SERIAL, d->serial);
    setc(ln, COL_REV, d->rev);
    setc(ln, COL_HCTL, d->hctl);
    setc(ln, COL_WWN, d->wwn);
    setc(ln, COL_STATE, d->state);
    setc(ln, COL_SCHED, d->sched);
    setnum(ln, COL_SIZE, d->size, 1);
    setnum(ln, COL_START, d->start, 0);
    setnum(ln, COL_FSSIZE, d->fssize, 1);
    setnum(ln, COL_FSAVAIL, d->fsavail, 1);
    setnum(ln, COL_FSUSED, d->fsused, 1);
    setc(ln, COL_FSTYPE, d->fstype);
    setc(ln, COL_FSVER, d->fsver);
    setc(ln, COL_LABEL, d->label);
    setc(ln, COL_UUID, d->uuid);
    setc(ln, COL_PARTUUID, d->partuuid);
    setc(ln, COL_PARTLABEL, d->partlabel);
    setc(ln, COL_PARTTYPE, d->parttype);
    setc(ln, COL_PARTTYPENAME, d->parttypename);
    setc(ln, COL_PTTYPE, d->pttype);
    setc(ln, COL_PTUUID, d->ptuuid);
    if (d->partn) { snprintf(b, sizeof(b), "%d", d->partn); setc(ln, COL_PARTN, b); }
    if (d->partflags) { snprintf(b, sizeof(b), "0x%llx", (unsigned long long) d->partflags);
                        setc(ln, COL_PARTFLAGS, b); }
    if (d->fsuse >= 0) { snprintf(b, sizeof(b), "%d%%", d->fsuse); setc(ln, COL_FSUSEPERC, b); }
    setc(ln, COL_MOUNTPOINTS, d->mountpoints);
    setc(ln, COL_FSROOTS, d->fsroots);
    if (d->mountpoints[0]) {
        char tmp[2048]; char *nl;
        snprintf(tmp, sizeof(tmp), "%s", d->mountpoints);
        nl = strchr(tmp, '\n'); if (nl) *nl = 0;
        setc(ln, COL_MOUNTPOINT, tmp);
    }
#define NUMC(id, val) do { if (colmap[id] >= 0) { \
        unsigned long long _v = (unsigned long long)(val); \
        snprintf(b, sizeof(b), "%llu", _v); setc(ln, id, b); \
        set_rawdata_u64(ln, colmap[id], (uint64_t) _v); } } while (0)
#define NUMC_NZ(id, val) do { if ((val) > 0) NUMC(id, val); } while (0)
#define BOOLC(id, val) do { if (colmap[id] >= 0 && (val) >= 0) \
        setc(ln, id, (val) ? "1" : "0"); } while (0)
    NUMC(COL_LOGSEC, d->logsec); NUMC(COL_PHYSEC, d->physec);
    NUMC(COL_MINIO, d->minio);   NUMC(COL_OPTIO, d->optio);
    NUMC(COL_DISCALN, d->discaln); NUMC(COL_DISCGRAN, d->discgran);
    NUMC_NZ(COL_DISCMAX, d->discmax);
    NUMC_NZ(COL_RA, d->ra); NUMC_NZ(COL_RQSIZE, d->rqsize);
    BOOLC(COL_RO, d->ro); BOOLC(COL_RM, d->rm); BOOLC(COL_ROTA, d->rota);
    BOOLC(COL_HOTPLUG, d->hotplug); BOOLC(COL_DISCZERO, d->disczero);
    BOOLC(COL_WSAME, d->wsame); BOOLC(COL_DAX, d->dax); BOOLC(COL_RAND, d->rnd);
#undef NUMC
#undef NUMC_NZ
#undef BOOLC
}

static void add_columns(const int *ids, size_t n)
{
    size_t i;
    int nc = 0;                          /* реальный номер колонки в таблице */
    memset(colmap, -1, sizeof(colmap));
    for (i = 0; i < n; i++) {
        int id = ids[i], flags;
        struct libscols_column *cl;
        if (id < 0 || id >= NCOLS || colmap[id] >= 0) continue;
        flags = infos[id].flags;         /* чтение только после проверки границ */
        if (!o_list && id == tree_id) flags |= SCOLS_FL_TREE;
        cl = scols_table_new_column(tb, infos[id].name, infos[id].whint, flags);
        if (!cl) continue;
        colmap[id] = nc++;
        scols_column_set_data_type(cl, infos[id].dtype);
        if (infos[id].dtype == SCOLS_DATA_U64) {
            scols_column_set_cmpfunc(cl, cmp_u64_cells, NULL);
            if (g_filter)                /* фильтры сравнивают байты, не строки */
                scols_column_set_data_func(cl, get_u64_cell, NULL);
        }
        if (id == COL_SIZE || id == COL_FSSIZE || id == COL_FSAVAIL || id == COL_FSUSED)
            scols_column_set_json_type(cl, o_bytes ? SCOLS_JSON_NUMBER : SCOLS_JSON_STRING);
        else
            scols_column_set_json_type(cl, infos[id].json);
    }
}

static int num_in(const int *arr, size_t n, unsigned v)
{
    size_t i;
    for (i = 0; i < n; i++) if ((unsigned) arr[i] == v) return 1;
    return 0;
}
static int bus_ok(const w32_dev_t *d)
{
    if (o_scsi)   return d->hctl[0] != 0;
    if (o_nvme)   return !strcmp(d->tran, "nvme");
    if (o_virtio) return !strcmp(d->tran, "virtio") || !strcmp(d->tran, "virtual");
    return 1;
}
static int visible(const w32_dev_t *d)
{
    if (!bus_ok(d)) return 0;
    if (n_excl && num_in(excl, n_excl, d->min)) return 0;
    if (n_incl && !num_in(incl, n_incl, d->min)) return 0;
    if (o_noempty && d->size == 0) return 0;
    if (!o_all && d->kind == W32_PART && d->size == 0) return 0;
    return 1;
}

/* Итеративный обход (явный стек в куче): без рекурсии и лимита глубины. */
struct emit_frame { w32_dev_t *d; struct libscols_line *ln; size_t next; };

static void emit_tree(w32_dev_t *root)
{
    struct emit_frame *st = NULL, *f;
    size_t cap = 0, sp = 0;
    struct libscols_line *ln;

    if (!root || !visible(root)) return;
    if (root->printed && (o_merge || g_nargs) && !o_inverse) return;

    for (;;) {
        w32_dev_t *d;
        size_t nrel;
        if (sp == 0) { d = root; ln = NULL; }
        else {
            f = &st[sp - 1];
            nrel = o_inverse ? f->d->nparent : f->d->nchild;
            if (f->next >= nrel) { f->d->onpath = 0; sp--; continue; }
            d = o_inverse ? f->d->parent[f->next] : f->d->child[f->next];
            f->next++;
            ln = f->ln;
            if (!d || d->onpath || !visible(d)) continue;
            if (d->printed && (o_merge || g_nargs) && !o_inverse) continue;
        }
        ln = scols_table_new_line(tb, ln);
        if (!ln) { if (sp == 0) break; continue; }
        fill(ln, d);
        d->printed = 1;
        if (o_nodeps) { if (sp == 0) break; continue; }
        if (sp == cap) {
            size_t nc = cap ? cap * 2 : 32;
            struct emit_frame *ns = (struct emit_frame *) realloc(st, nc * sizeof(*st));
            if (!ns) { if (sp == 0) break; continue; }
            st = ns; cap = nc;
        }
        d->onpath = 1;
        st[sp].d = d; st[sp].ln = ln; st[sp].next = 0; sp++;
        if (sp == 1 && (o_nodeps ||
            (o_inverse ? d->nparent == 0 : d->nchild == 0))) {
            d->onpath = 0; sp--; break;
        }
    }
    while (sp) { st[--sp].d->onpath = 0; }
    free(st);
}

static int match_arg(const w32_dev_t *d, const char *a)
{
    if (!a || strlen(a) >= 480) {
        warnx("argument too long: %s", a ? a : "(null)");
        return 0;
    }
    char f[512];
    const char *p = a;
    if (!strncmp(p, "\\\\.\\", 4) || !strncmp(p, "//./", 4)) p += 4;
    else if (!strncmp(p, "\\\\?\\", 4)) p += 4;
    snprintf(f, sizeof(f), "%s", p);
    size_t n = strlen(f);
    while (n > 2 && f[n-1] == '\\') f[--n] = 0;

    if (!_stricmp(f, d->name) || !_stricmp(a, d->path)) return 1;
    if (n == 1 && isalpha((unsigned char) f[0])) { f[1] = ':'; f[2] = '\\'; f[3] = 0; }
    else if (n == 2 && f[1] == ':') { f[2] = '\\'; f[3] = 0; }
    if (isdigit((unsigned char) f[0]) && !strpbrk(f, ":\\-")) {
        char nm[64];
        snprintf(nm, sizeof(nm), "PhysicalDrive%s", f);
        if (!_stricmp(nm, d->name)) return 1;
    }
    if (d->mountpoints[0]) {
        char mp[2048]; char *sv = NULL, *tk;
        snprintf(mp, sizeof(mp), "%s", d->mountpoints);
        for (tk = strtok_s(mp, "\n", &sv); tk; tk = strtok_s(NULL, "\n", &sv)) {
            char t[512]; size_t tl;
            snprintf(t, sizeof(t), "%s", tk);
            tl = strlen(t);
            while (tl > 3 && t[tl-1] == '\\') t[--tl] = 0;
            if (!_stricmp(f, t) || !_stricmp(f, tk)) return 1;
        }
    }
    return 0;
}

static void apply_filter(void)
{
    struct libscols_iter *it = scols_new_iter(SCOLS_ITER_BACKWARD);
    struct libscols_line *ln;
    if (!it) return;
    while (scols_table_next_line(tb, it, &ln) == 0) {
        int status = 0;
        if (scols_line_apply_filter(ln, fltr, &status) != 0) continue;
        if (!status && !scols_line_has_children(ln))
            scols_table_remove_line(tb, ln);
    }
    scols_free_iter(it);
}

static void parse_list(const char *s, int *arr, size_t *n, size_t max)
{
    char buf[1024]; char *sv = NULL, *tk;
    snprintf(buf, sizeof(buf), "%s", s);
    for (tk = strtok_s(buf, ",", &sv); tk; tk = strtok_s(NULL, ",", &sv)) {
        char *end = NULL;
        unsigned long v;
        if (*n >= max) { warnx("device list truncated at %zu entries", max); break; }
        errno = 0;
        v = strtoul(tk, &end, 10);
        if (errno || end == tk || (end && *end) || v > INT_MAX) {
            warnx("invalid device number: '%s'", tk);
            continue;
        }
        arr[(*n)++] = (int) v;
    }
}

static int name2col(const char *s)
{
    int i;
    for (i = 0; i < NCOLS; i++)
        if (!_stricmp(infos[i].name, s)) return i;
    return -1;
}
static void usage(FILE *out)
{
    int i;
    fprintf(out,
"Usage: lsblk [options] [<device> ...]\n\n"
"List information about block devices (native Windows 10+ port).\n\n"
"Options:\n"
" -a, --all            print all devices\n"
" -A, --noempty        don't print empty devices\n"
" -b, --bytes          print SIZE in bytes\n"
" -d, --nodeps         don't print slaves or holders\n"
" -D, --discards       print discard capabilities\n"
" -e, --exclude <list> exclude devices by minor number\n"
" -I, --include <list> show only devices with specified minor numbers\n"
" -f, --fs             output info about filesystems\n"
" -i, --ascii          use ascii characters only\n"
" -J, --json           JSON output\n"
" -l, --list           list format\n"
" -M, --merge          group parents of sub-trees\n"
" -n, --noheadings     don't print headings\n"
" -o, --output <list>  output columns\n"
" -O, --output-all     output all columns\n"
" -p, --paths          print complete device path\n"
" -P, --pairs          key=\"value\" output\n"
" -r, --raw            raw output\n"
" -s, --inverse        inverse dependencies\n"
" -S, --scsi           only devices with HCTL\n"
" -t, --topology       topology info\n"
" -T, --tree[=<col>]   tree format\n"
" -x, --sort <col>     sort output by column\n"
" -y, --shellvar       shell variable output\n"
"     --nvme           only NVMe devices\n"
"     --virtio         only virtio devices\n"
"     --filter <expr>  print only lines matching the filter\n"
"     --no-wmi         disable Storage Spaces (WMI) discovery\n"
"     --color[=<when>] auto|always|never\n"
" -V, --version        version\n"
" -h, --help           this help\n\n"
"Columns:\n");
    for (i = 0; i < NCOLS; i++) fprintf(out, " %13s  %s\n", infos[i].name, infos[i].help);
}

int main(int argc, char **argv)
{
    int c, i, sort_id = -1, use_wmi = 1, colormode = UL_COLORMODE_AUTO;
    int o_ascii = 0, o_json = 0, o_nohdr = 0, o_export = 0, o_raw = 0, o_shellvar = 0;
    int outids[NCOLS]; size_t nout = 0;
    int bad_args = 0;
    const char *filter_str = NULL;
    size_t k;
    static const struct option longopts[] = {
        {"all",0,0,'a'},{"noempty",0,0,'A'},{"bytes",0,0,'b'},{"nodeps",0,0,'d'},
        {"discards",0,0,'D'},{"exclude",1,0,'e'},{"include",1,0,'I'},{"fs",0,0,'f'},
        {"help",0,0,'h'},{"ascii",0,0,'i'},{"json",0,0,'J'},{"list",0,0,'l'},
        {"merge",0,0,'M'},{"noheadings",0,0,'n'},{"output",1,0,'o'},{"output-all",0,0,'O'},
        {"paths",0,0,'p'},{"pairs",0,0,'P'},{"raw",0,0,'r'},{"inverse",0,0,'s'},
        {"scsi",0,0,'S'},{"topology",0,0,'t'},{"tree",2,0,'T'},{"sort",1,0,'x'},
        {"shellvar",0,0,'y'},{"version",0,0,'V'},{"nvme",0,0,'N'},{"virtio",0,0,'v'},
        {"filter",1,0,'F'},{"no-wmi",0,0,'W'},{"color",2,0,'C'},
        {NULL,0,0,0}
    };

    w32_progname(argv[0]);
    w32_console_init();
    TRACE_INIT();

    /* единственный проход getopt: флаги формата копятся и применяются к tb ниже */
    while ((c = getopt_long(argc, argv, "aAbdD:e:I:fhiJlMno:OpPrsStT::x:yV", longopts, NULL)) != -1) {
        switch (c) {
        case 'a': o_all = 1; break;
        case 'A': o_noempty = 1; break;
        case 'b': o_bytes = 1; break;
        case 'd': o_nodeps = 1; break;
        case 'D': nout = 0; for (k = 0; k < sizeof(disccols)/sizeof(disccols[0]); k++) outids[nout++] = disccols[k]; break;
        case 'e': parse_list(optarg, excl, &n_excl, 256); break;
        case 'I': parse_list(optarg, incl, &n_incl, 256); break;
        case 'f': nout = 0; for (k = 0; k < sizeof(fscols)/sizeof(fscols[0]); k++) outids[nout++] = fscols[k]; break;
        case 'h': usage(stdout); return EXIT_SUCCESS;
        case 'i': o_ascii = 1; break;
        case 'J': o_json = 1; break;
        case 'l': o_list = 1; break;
        case 'M': o_merge = 1; break;
        case 'n': o_nohdr = 1; break;
        case 'o': {
            char buf[2048]; char *sv = NULL, *tk;
            nout = 0;                    /* -o переопределяет пресеты: последний ключ побеждает */
            snprintf(buf, sizeof(buf), "%s", optarg);
            for (tk = strtok_s(buf, ",", &sv); tk; tk = strtok_s(NULL, ",", &sv)) {
                int id = name2col(tk);
                if (id < 0) errx(EXIT_FAILURE, "unknown column: %s", tk);
                if (nout < NCOLS) outids[nout++] = id;
            }
            break;
        }
        case 'O': nout = 0; for (i = 0; i < NCOLS; i++) outids[nout++] = i; break;
        case 'p': o_paths = 1; break;
        case 'P': o_export = 1; break;
        case 'r': o_raw = 1; break;
        case 'y': o_shellvar = 1; break;
        case 's': o_inverse = 1; break;
        case 'S': o_scsi = 1; break;
        case 'N': o_nvme = 1; break;
        case 'v': o_virtio = 1; break;
        case 't': nout = 0; for (k = 0; k < sizeof(topocols)/sizeof(topocols[0]); k++) outids[nout++] = topocols[k]; break;
        case 'T':
            o_list = 0;
            if (optarg) { int id = name2col(optarg);
                          if (id < 0) errx(EXIT_FAILURE, "unknown column: %s", optarg);
                          tree_id = id; }
            break;
        case 'x': sort_id = name2col(optarg);
                  if (sort_id < 0) errx(EXIT_FAILURE, "unknown column: %s", optarg);
                  break;
        case 'F': filter_str = optarg; break;
        case 'W': use_wmi = 0; break;
        case 'C': colormode = colormode_or_err(optarg ? optarg : "auto"); break;
        case 'V': printf("lsblk from util-linux %s (Windows native port)\n", PACKAGE_VERSION);
                  return EXIT_SUCCESS;
        default: usage(stderr); return EXIT_FAILURE;
        }
    }

    g_nargs = argc - optind;
    g_filter = filter_str != NULL;

    if (sort_id >= 0 && !o_list)
        errx(EXIT_FAILURE, "--sort cannot be used with tree output (use -l)");

    if (!nout) for (k = 0; k < sizeof(defcols)/sizeof(defcols[0]); k++) outids[nout++] = defcols[k];

    colors_init(colormode, "lsblk");
    tb = scols_new_table();
    if (!tb) err(EXIT_FAILURE, "failed to allocate output table");
    scols_table_set_name(tb, "blockdevices");
    scols_table_enable_colors(tb, colors_wanted());
    scols_table_set_termforce(tb, isatty(STDOUT_FILENO) ? SCOLS_TERMFORCE_AUTO
                                                        : SCOLS_TERMFORCE_NEVER);
    if (o_ascii)    scols_table_enable_ascii(tb, 1);
    if (o_json)     scols_table_enable_json(tb, 1);
    if (o_nohdr)    scols_table_enable_noheadings(tb, 1);
    if (o_export)   scols_table_enable_export(tb, 1);
    if (o_raw)      scols_table_enable_raw(tb, 1);
    if (o_shellvar) scols_table_enable_shellvar(tb, 1);

    add_columns(outids, nout);
    TR(CLI, "columns=%zu tree=%d list=%d bytes=%d", nout, tree_id, o_list, o_bytes);

    if (filter_str) {
        fltr = scols_new_filter(NULL);
        if (!fltr || scols_filter_parse_string(fltr, filter_str) != 0)
            errx(EXIT_FAILURE, "filter parse error: %s",
                 fltr ? scols_filter_get_errmsg(fltr) : "out of memory");
    }

    if (w32_scan(&devs, use_wmi) != 0)
        warnx("no block devices found");
    TR(CLI, "devices=%zu args=%d sort=%d filter=%s", devs.n, g_nargs, sort_id,
       filter_str ? filter_str : "(none)");

    if (g_nargs) {
        int j;
        for (k = 0; k < devs.n; k++)
            for (j = optind; j < argc; j++)
                if (match_arg(devs.v[k], argv[j])) { devs.v[k]->matched = 1; break; }
        for (j = optind; j < argc; j++) {   /* ругаемся на КАЖДЫЙ несовпавший аргумент */
            int found = 0;
            for (k = 0; k < devs.n; k++)
                if (match_arg(devs.v[k], argv[j])) { found = 1; break; }
            if (!found) { warnx("%s: not a block device", argv[j]); bad_args = 1; }
        }
    }

    for (k = 0; k < devs.n; k++) {
        w32_dev_t *d = devs.v[k];
        int root;
        if (g_nargs)         root = d->matched;
        else if (!o_inverse) root = (d->nparent == 0);
        else                 root = (d->nchild == 0);
        if (root) emit_tree(d);
    }

    if (fltr) apply_filter();

    if (sort_id >= 0 && colmap[sort_id] >= 0) {
        struct libscols_column *cl = scols_table_get_column(tb, (size_t) colmap[sort_id]);
        if (cl) scols_sort_table(tb, cl);   /* cmp_u64_cells навешан в add_columns */
    }

    if (g_nargs && scols_table_get_nlines(tb) == 0) {
        if (fltr) scols_unref_filter(fltr);
        scols_unref_table(tb);
        w32_list_free(&devs);
        raw_free_all();
        return EXIT_FAILURE;
    }

    scols_print_table(tb);
    if (fltr) scols_unref_filter(fltr);
    scols_unref_table(tb);
    w32_list_free(&devs);
    raw_free_all();
    return bad_args ? EXIT_FAILURE : EXIT_SUCCESS;
}
