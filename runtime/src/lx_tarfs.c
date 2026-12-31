// Files straight out of tar archives, read-only, without unpacking them: ROOT/packs/NAME.tar. Paths in an archive start at "/", its
// files appear beside those on the card, and win over them. Thousands of small files take far longer to copy to a card and to open
// there than to read out of one file.
// tools/mods.py puts an index in front, a member called .index: then an archive is ready at once. Any other is read through at every start.
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "lx.h"
#include "lx_tarfs.h"

enum { MAXARCS = 32, BLOCK = 256 << 10, BLOCKS = 8 };
static int arcs[MAXARCS], narcs;
static TarNode **table;              // open-addressed hash on the path
static size_t tabcap, count;
static Mutex io_lock;                // one for all reads: the card does one thing at a time anyway
static struct { int arc; uint32_t used; uint64_t at; size_t len; uint8_t *data; } cache[BLOCKS];   // small files that are read together lie together

static uint64_t hash(const char *s) { uint64_t h = 1469598103934665603ull; for (; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull; return h; }

static TarNode *find(const char *path) {
    if (!table) return NULL;
    for (size_t i = hash(path) & (tabcap - 1);; i = (i + 1) & (tabcap - 1))
        if (!table[i] || !strcmp(table[i]->path, path)) return table[i];
}
static void insert(TarNode *n) {
    size_t i = hash(n->path) & (tabcap - 1);
    while (table[i]) i = (i + 1) & (tabcap - 1);
    table[i] = n;
}

// the node for a path, made with the folders above it if it is new
static TarNode *node(const char *path) {
    TarNode *n = find(path);
    if (n) return n;
    if (++count * 2 > tabcap) {
        size_t old = tabcap;
        TarNode **t = table;
        table = calloc(tabcap = old ? old * 2 : 4096, sizeof *table);
        for (size_t i = 0; i < old; i++) if (t[i]) insert(t[i]);
        free(t);
    }
    n = calloc(1, sizeof *n);
    n->path = strdup(path);
    n->is_dir = 1;
    char *slash = strrchr(n->path, '/');
    n->name = slash ? slash + 1 : n->path;
    insert(n);
    if (slash) {
        *slash = 0;
        TarNode *up = node(n->path);
        *slash = '/';
        n->next = up->child; up->child = n;
    }
    return n;
}

static void add(const char *path, int arc, int is_dir, uint64_t off, uint64_t size, uint32_t mtime) {
    while (!strncmp(path, "./", 2)) path += 2;
    if (!*path || !strcmp(path, ".")) return;
    TarNode *n = node(path);
    n->arc = arc; n->is_dir = is_dir; n->off = off; n->size = is_dir ? 0 : size; n->mtime = mtime;
}

static size_t raw(int arc, void *buf, size_t len, uint64_t at) {
    size_t done = 0;
    if (lseek(arcs[arc], at, SEEK_SET) < 0) return 0;
    while (done < len) {
        ssize_t r = read(arcs[arc], (char *)buf + done, len - done);
        if (r <= 0) break;   // the end of the file is an error here (fsdev)
        done += r;
    }
    return done;
}
static int block(int arc, uint64_t at) {
    static uint32_t clock;
    int old = 0;
    for (int i = 0; i < BLOCKS; i++) {
        if (cache[i].len && cache[i].arc == arc && cache[i].at == at) { cache[i].used = ++clock; return i; }
        if (cache[i].used < cache[old].used) old = i;
    }
    if (!cache[old].data && !(cache[old].data = malloc(BLOCK))) lx_fatal("no memory to read packs/*.tar\n");
    cache[old].arc = arc; cache[old].at = at; cache[old].used = ++clock;
    cache[old].len = raw(arc, cache[old].data, BLOCK, at);
    return old;
}
static ssize_t get(int arc, void *buf, size_t len, uint64_t at) {
    size_t done = 0;
    mutexLock(&io_lock);
    while (done < len) {
        size_t k;
        if (len - done >= BLOCK) k = raw(arc, (char *)buf + done, len - done, at + done);   // big ones go straight to their place
        else {
            size_t skip = (at + done) % BLOCK;
            int i = block(arc, at + done - skip);
            k = cache[i].len > skip ? cache[i].len - skip : 0;
            if (k > len - done) k = len - done;
            memcpy((char *)buf + done, cache[i].data + skip, k);
        }
        if (!k) break;
        done += k;
    }
    mutexUnlock(&io_lock);
    return done || !len ? (ssize_t)done : -LX_EIO;
}
ssize_t lx_tarfs_pread(const TarNode *n, void *buf, size_t len, uint64_t off) {
    if (off >= n->size) return 0;
    return get(n->arc, buf, len < n->size - off ? len : n->size - off, n->off + off);
}

static uint64_t octal(const char *s, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n && s[i]; i++) if (s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i] - '0');
    return v;
}
static void walk(int arc) {
    char hdr[512], name[4200], longname[4096] = "";
    uint64_t at = 0;
    while (get(arc, hdr, 512, at) == 512 && hdr[0]) {
        uint64_t size = octal(hdr + 124, 12);
        char type = hdr[156];
        at += 512;
        if (type == 'L') {   // GNU: the next member's name
            size_t n = size < sizeof longname - 1 ? size : sizeof longname - 1;
            get(arc, longname, n, at); longname[n] = 0;
        } else {
            if (*longname) snprintf(name, sizeof name, "%s", longname);
            else snprintf(name, sizeof name, "%.155s%s%.100s", hdr + 345, hdr[345] ? "/" : "", hdr);
            *longname = 0;
            for (size_t l = strlen(name); l && name[l - 1] == '/';) name[--l] = 0;
            if (type == '5' || type == '0' || !type) add(name, arc, type == '5', at, size, octal(hdr + 136, 12));
        }
        at += (size + 511) & ~511ull;
    }
}
// .index: for every file and folder { u64 offset, u64 size, u32 mtime, u8 folder, u16 length of the name } and the name
static int indexed(int arc) {
    char hdr[512], name[4200];
    if (get(arc, hdr, 512, 0) != 512 || strcmp(hdr, ".index")) return 0;
    uint64_t size = octal(hdr + 124, 12);
    uint8_t *b = malloc(size), *p = b;
    int ok = b && get(arc, b, size, 512) == (ssize_t)size;
    while (ok && b + size - p > 23) {
        uint64_t off, len; uint32_t t; uint16_t l;
        memcpy(&off, p, 8); memcpy(&len, p + 8, 8); memcpy(&t, p + 16, 4); memcpy(&l, p + 21, 2);
        if (l >= sizeof name || l > b + size - p - 23) { ok = 0; break; }
        memcpy(name, p + 23, l); name[l] = 0;
        add(name, arc, p[20], off, len, t);
        p += 23 + l;
    }
    free(b);
    return ok;
}

void lx_tarfs_init(void) {
    char name[600];
    DIR *d = opendir(LX_ROOT "/packs");
    for (struct dirent *e; d && narcs < MAXARCS && (e = readdir(d));) {
        size_t l = strlen(e->d_name), before = count;
        if (l < 5 || strcmp(e->d_name + l - 4, ".tar")) continue;
        snprintf(name, sizeof name, LX_ROOT "/packs/%s", e->d_name);
        if ((arcs[narcs] = open(name, O_RDONLY)) < 0) continue;
        int fast = indexed(narcs);
        if (!fast) walk(narcs);
        narcs++;
        lx_logf("packs/%s: %lu files and folders%s\n", e->d_name, (unsigned long)(count - before), fast ? "" : ", without an index");
    }
    if (d) closedir(d);
}

TarNode *lx_tarfs_lookup(const char *lp) { return lp[0] == '/' && lp[1] ? find(lp + 1) : NULL; }
TarNode *lx_tarfs_child(const TarNode *dir, const char *name) {
    char p[2048];
    snprintf(p, sizeof p, "%s/%s", dir->path, name);
    return find(p);
}
