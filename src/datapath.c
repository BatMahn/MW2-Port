/* datapath.c - see datapath.h. POSIX (Linux, macOS). */
#include "datapath.h"

#include <dirent.h>
#include <ctype.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define ISO_SECTOR 2048

typedef struct {
    int      is_iso;
    char     path[1024];   /* folder, or image file */
    uint32_t iso_lba;      /* ISO: extent of the root (or subdir) directory */
    uint32_t iso_size;
} dp_root;

static dp_root g_roots[DP_MAX_ROOTS];
static int     g_root_count, g_env_added;

/* ---- path helpers -------------------------------------------------------- */

/* Split the next component off a DOS path. Returns 0 at end, -1 on a bad or
 * escaping component, 1 when comp holds a component. */
static int next_component(const char **pp, char *comp, size_t complen)
{
    const char *p = *pp;
    size_t len;
    for (;;) {
        while (*p == '\\' || *p == '/') p++;
        if (!*p) { *pp = p; return 0; }
        len = strcspn(p, "\\/");
        if (len >= complen) return -1;
        memcpy(comp, p, len);
        comp[len] = '\0';
        p += len;
        if (strcmp(comp, ".") == 0) continue;
        if (strcmp(comp, "..") == 0) return -1; /* never escape the root */
        *pp = p;
        return 1;
    }
}

static const char *skip_drive(const char *p)
{
    return (p[0] && p[1] == ':') ? p + 2 : p;
}

/* ---- folder roots -------------------------------------------------------- */

static int match_entry(const char *dir, const char *want, char *found, size_t foundlen)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int ok = -1;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL) {
        if (strcasecmp(e->d_name, want) == 0 && strlen(e->d_name) < foundlen) {
            strcpy(found, e->d_name);
            ok = 0;
            if (strcmp(e->d_name, want) == 0) break; /* exact case wins */
        }
    }
    closedir(d);
    return ok;
}

static int resolve_in_dir(const char *root, const char *dos_path, char *out, size_t outlen)
{
    char cur[2048], comp[256], hit[256];
    const char *p = skip_drive(dos_path);
    int r;

    if (strlen(root) >= sizeof cur) return -1;
#ifdef MW2_CLASSIC_MAC
    /* HFS and the usual HFS+ volume already match names case-insensitively. */
    struct stat st;
    size_t used = strlen(root);
    memcpy(cur, root, used + 1);
    while ((r = next_component(&p, comp, sizeof comp)) == 1) {
        size_t n = strlen(comp);
        if (used + 1 + n >= sizeof cur) return -1;
        cur[used++] = '/';
        memcpy(cur + used, comp, n + 1);
        used += n;
    }
    if (r < 0) return -1;
    if (used < outlen && stat(cur, &st) == 0) {
        memcpy(out, cur, used + 1);
        return 0;
    }
    p = skip_drive(dos_path);
#endif
    strcpy(cur, root);
    while ((r = next_component(&p, comp, sizeof comp)) == 1) {
        if (match_entry(cur, comp, hit, sizeof hit) != 0) return -1;
        if (strlen(cur) + 1 + strlen(hit) >= sizeof cur) return -1;
        strcat(cur, "/");
        strcat(cur, hit);
    }
    if (r < 0 || strlen(cur) >= outlen) return -1;
    strcpy(out, cur);
    return 0;
}

/* ---- ISO 9660 roots ------------------------------------------------------ */

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct {
    FILE *file;
    uint64_t offset;
    uint32_t sectors;
    unsigned stride, payload;
} iso_track;

static int iso_read(const iso_track *track, uint32_t lba, unsigned char data[ISO_SECTOR])
{
    if (lba >= track->sectors) return -1;
    const uint64_t offset = track->offset + (uint64_t)lba * track->stride + track->payload;
#ifdef _WIN32
    if (_fseeki64(track->file, (int64_t)offset, SEEK_SET) != 0) return -1;
#else
    if (fseeko(track->file, (off_t)offset, SEEK_SET) != 0) return -1;
#endif
    return fread(data, 1, ISO_SECTOR, track->file) == ISO_SECTOR ? 0 : -1;
}

static int iso_primary(const iso_track *track, unsigned char data[ISO_SECTOR])
{
    for (uint32_t lba = 16; lba < 48; lba++) {
        if (iso_read(track, lba, data) != 0 || memcmp(data + 1, "CD001", 5) || data[0] == 255) break;
        if (data[0] == 1) return data[156] >= 34 ? 0 : -1;
    }
    return -1;
}

/* "MW2.PRJ;1" and "MW2.PRJ" both match "mw2.prj"; "README." matches "readme". */
static int iso_name_eq(const unsigned char *name, size_t len, const char *want)
{
    size_t n = 0, w = strlen(want);
    while (n < len && name[n] != ';') n++;
    if (n > 0 && name[n - 1] == '.') n--;
    return n == w && strncasecmp((const char *)name, want, n) == 0;
}

/* Find want in the directory at (lba, size). Fills the entry's extent. */
static int iso_find(const iso_track *track, uint32_t lba, uint32_t size, const char *want,
                    uint32_t *out_lba, uint32_t *out_size, int *is_dir)
{
    unsigned char sec[ISO_SECTOR];
    uint32_t done;
    for (done = 0; done < size && done <= UINT32_MAX - ISO_SECTOR; done += ISO_SECTOR) {
        size_t off = 0;
        if (lba > UINT32_MAX - done / ISO_SECTOR || iso_read(track, lba + done / ISO_SECTOR, sec) != 0) return -1;
        while (off < ISO_SECTOR) {
            unsigned rl = sec[off];
            if (rl == 0) break;                         /* rest of sector is padding */
            if (rl < 34 || off + rl > ISO_SECTOR) return -1;
            {
                unsigned nl = sec[off + 32];
                if (33u + nl <= rl && iso_name_eq(sec + off + 33, nl, want)) {
                    *out_lba = rd32(sec + off + 2);
                    *out_size = rd32(sec + off + 10);
                    *is_dir = (sec[off + 25] & 2) != 0;
                    return 0;
                }
            }
            off += rl;
        }
    }
    return -1;
}

/* Walk dos_path from the root directory. */
static int iso_lookup(const iso_track *track, uint32_t lba, uint32_t size, const char *dos_path,
                      uint32_t *out_lba, uint32_t *out_size, int *is_dir)
{
    char comp[256];
    const char *p = skip_drive(dos_path);
    int r, dir = 1;
    while ((r = next_component(&p, comp, sizeof comp)) == 1) {
        if (!dir) return -1;
        if (iso_find(track, lba, size, comp, &lba, &size, &dir) != 0) return -1;
    }
    if (r < 0) return -1;
    *out_lba = lba;
    *out_size = size;
    *is_dir = dir;
    return 0;
}

int dp_add_iso_root(const char *iso_path, const char *subdir)
{
    unsigned char pvd[ISO_SECTOR];
    dp_root *r;
    FILE *f;
    int dir = 0, ok;

    if (!iso_path || !*iso_path || g_root_count >= DP_MAX_ROOTS) return -1;
    if (strlen(iso_path) >= sizeof g_roots[0].path) return -1;
    f = fopen(iso_path, "rb");
    if (!f) return -1;
    r = &g_roots[g_root_count];
    const iso_track track = {f, 0, UINT32_MAX, ISO_SECTOR, 0};
    ok = iso_primary(&track, pvd) == 0;
    if (ok) {
        r->iso_lba = rd32(pvd + 156 + 2);    /* root directory record */
        r->iso_size = rd32(pvd + 156 + 10);
        if (subdir && *subdir)
            ok = iso_lookup(&track, r->iso_lba, r->iso_size, subdir, &r->iso_lba, &r->iso_size, &dir) == 0 && dir;
    }
    fclose(f);
    if (!ok) return -1;
    r->is_iso = 1;
    strcpy(r->path, iso_path);
    g_root_count++;
    return 0;
}

static int iso_extent_valid(const iso_track *track, uint32_t lba, uint32_t bytes)
{
    return lba < track->sectors && (bytes + (uint64_t)ISO_SECTOR - 1) / ISO_SECTOR <= track->sectors - lba;
}

/* Use ISO's primary names, without version numbers or special directory entries. */
static int iso_export_name(char name[256], const unsigned char *record, size_t len)
{
    const unsigned count = record[32];
    if (!count || 33u + count > len) return -1;
    if (count == 1 && record[33] <= 1) return 0;
    size_t n = 0;
    while (n < count && record[33 + n] != ';') {
        const unsigned char c = record[33 + n];
        if (!isalnum(c) && c != '_' && c != '.' && c != '-' && c != '$' && c != '~') return -1;
        name[n++] = (char)c;
    }
    while (n && name[n - 1] == '.') n--;
    if (!n || name[0] == '.') return -1;
    name[n] = 0;
    const size_t stem = strcspn(name, ".");
    if ((stem == 3 && (!strncasecmp(name, "CON", 3) || !strncasecmp(name, "PRN", 3) ||
                       !strncasecmp(name, "AUX", 3) || !strncasecmp(name, "NUL", 3))) ||
        (stem == 4 && isdigit((unsigned char)name[3]) &&
         (!strncasecmp(name, "COM", 3) || !strncasecmp(name, "LPT", 3)))) return -1;
    return 1;
}

static int iso_export_file(const iso_track *track, uint32_t lba, uint32_t size, const char *path)
{
    FILE *dest = fopen(path, "wb");
    if (!dest) return -1;
    unsigned char sector[ISO_SECTOR];
    int result = 0;
    while (size && result == 0) {
        const size_t count = size < ISO_SECTOR ? size : ISO_SECTOR;
        if (iso_read(track, lba++, sector) != 0 || fwrite(sector, 1, count, dest) != count) result = -1;
        size -= (uint32_t)count;
    }
    if (fclose(dest) != 0) result = -1;
    return result;
}

static int iso_export_dir(const iso_track *track, uint32_t lba, uint32_t size, const char *path,
                          int depth, unsigned *entries)
{
    if (depth > 12 || !iso_extent_valid(track, lba, size)) return -1;
    unsigned char sector[ISO_SECTOR];
    while (size) {
        if (iso_read(track, lba++, sector) != 0) return -1;
        const size_t bytes = size < ISO_SECTOR ? size : ISO_SECTOR;
        for (size_t at = 0; at < bytes && sector[at]; at += sector[at]) {
            const unsigned char *record = sector + at;
            if (record[0] < 34 || record[0] > bytes - at || !*entries) return -1;
            char name[256], target[1024];
            const int named = iso_export_name(name, record, record[0]);
            if (named < 0 || (record[25] & 0x80)) return -1;
            if (!named) continue;
            --*entries;
            const int n = snprintf(target, sizeof target, "%s/%s", path, name);
            if (n < 0 || (size_t)n >= sizeof target) return -1;
            const uint32_t start = rd32(record + 2), len = rd32(record + 10);
            if (!iso_extent_valid(track, start, len)) return -1;
            if (record[25] & 2) {
                if (mkdir(target, 0755) != 0 || iso_export_dir(track, start, len, target, depth + 1, entries) != 0) return -1;
            } else if (iso_export_file(track, start, len, target) != 0) return -1;
        }
        size -= (uint32_t)bytes;
    }
    return 0;
}

int dp_export_disc(const char *image, uint64_t offset, uint32_t sectors, unsigned stride, unsigned payload,
                   const char *dest)
{
    if (stride < ISO_SECTOR || payload > stride - ISO_SECTOR) return -1;
    struct stat info;
    if (stat(image, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 || offset >= (uint64_t)info.st_size)
        return -1;
    const uint64_t available = ((uint64_t)info.st_size - offset) / stride;
    if (!sectors && available <= UINT32_MAX) sectors = (uint32_t)available;
    if (sectors > available || sectors <= 16) return -1;
    FILE *file = fopen(image, "rb");
    if (!file) return -1;
    iso_track track = {file, offset, sectors, stride, payload};
    unsigned char pvd[ISO_SECTOR];
    int result = -1;
    if (iso_primary(&track, pvd) == 0) {
        const uint32_t volume = rd32(pvd + 80);
        unsigned entries = 8192;
        if (volume > 16 && volume <= sectors) {
            track.sectors = volume;
            result = iso_export_dir(&track, rd32(pvd + 158), rd32(pvd + 166), dest, 0, &entries);
        }
    }
    fclose(file);
    return result;
}

/* ---- public API ---------------------------------------------------------- */

int dp_add_root(const char *dir)
{
    struct stat st;
    size_t n;
    dp_root *r;
    if (!dir || !*dir || g_root_count >= DP_MAX_ROOTS) return -1;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    n = strlen(dir);
    if (n >= sizeof g_roots[0].path) return -1;
    r = &g_roots[g_root_count];
    memset(r, 0, sizeof *r);
    memcpy(r->path, dir, n + 1);
    while (n > 1 && r->path[n - 1] == '/') r->path[--n] = '\0';
    g_root_count++;
    return 0;
}

void dp_clear_roots(void) { g_root_count = 0; g_env_added = 0; }

void dp_add_disc_roots(const char *disc)
{
    struct stat st;
    if (!disc || !disc[0] || stat(disc, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        char mech2[2048];
        if (dp_resolve_in(disc, "MECH2", mech2, sizeof mech2) == 0) dp_add_root(mech2);
        dp_add_root(disc);
    } else if (S_ISREG(st.st_mode)) {
        dp_add_iso_root(disc, "MECH2");
        dp_add_iso_root(disc, NULL);
    }
}

void dp_add_roots_from_env(void)
{
    if (g_env_added) return;   /* idempotent: the mission loader and the sim both call it */
    g_env_added = 1;
    dp_add_root(getenv("MW2_INSTALL_DIR"));
    dp_add_disc_roots(getenv("MW2_CD_DIR"));
    dp_add_disc_roots(getenv("MW2_CD_IMAGE"));
}

int dp_resolve(const char *dos_path, char *out, size_t outlen)
{
    int i;
    for (i = 0; i < g_root_count; i++)
        if (!g_roots[i].is_iso && resolve_in_dir(g_roots[i].path, dos_path, out, outlen) == 0) return 0;
    return -1;
}

int dp_resolve_in(const char *root, const char *dos_path, char *out, size_t outlen)
{
    return root && *root ? resolve_in_dir(root, dos_path, out, outlen) : -1;
}

int dp_read_file(const char *dos_path, unsigned char **data, size_t *len)
{
    int i;
    *data = NULL;
    *len = 0;
    for (i = 0; i < g_root_count; i++) {
        const dp_root *r = &g_roots[i];
        unsigned char *buf;
        size_t n;
        FILE *f;

        if (r->is_iso) {
            uint32_t lba, size;
            int dir;
            f = fopen(r->path, "rb");
            if (!f) continue;
            const iso_track track = {f, 0, UINT32_MAX, ISO_SECTOR, 0};
            if (iso_lookup(&track, r->iso_lba, r->iso_size, dos_path, &lba, &size, &dir) != 0 || dir ||
                fseek(f, (long)lba * ISO_SECTOR, SEEK_SET) != 0) {
                fclose(f);
                continue;
            }
            n = size;
        } else {
            char path[2048];
            struct stat st;
            if (resolve_in_dir(r->path, dos_path, path, sizeof path) != 0) continue;
            if (stat(path, &st) != 0 || S_ISDIR(st.st_mode)) continue;
            f = fopen(path, "rb");
            if (!f) continue;
            n = (size_t)st.st_size;
        }
        buf = malloc(n ? n : 1);
        if (!buf || fread(buf, 1, n, f) != n) { free(buf); fclose(f); return -1; }
        fclose(f);
        *data = buf;
        *len = n;
        return 0;
    }
    return -1;
}

FILE *dp_fopen(const char *dos_path, const char *mode)
{
    char path[2048];
    int i;
    if (dp_resolve(dos_path, path, sizeof path) == 0) return fopen(path, mode);
    if (mode[0] == 'w' || mode[0] == 'a') {
        /* new file: create it in the first folder root, keeping the DOS name */
        for (i = 0; i < g_root_count; i++) {
            const char *p = skip_drive(dos_path);
            char comp[256];
            const char *q = p;
            size_t k, n;
            int r;
            if (g_roots[i].is_iso) continue;
            while ((r = next_component(&q, comp, sizeof comp)) == 1) {}
            if (r < 0) return NULL;
            while (*p == '\\' || *p == '/') p++;
            n = (size_t)snprintf(path, sizeof path, "%s/%s", g_roots[i].path, p);
            if (n >= sizeof path) return NULL;
            for (k = strlen(g_roots[i].path); path[k]; k++)
                if (path[k] == '\\') path[k] = '/';
            return fopen(path, mode);
        }
    }
    return NULL;
}
