#pragma once
#include <stdint.h>
#include <sys/types.h>

typedef struct TarNode {
    char *path;              // without the first slash
    const char *name;        // last component
    int is_dir, arc;         // arc: which archive
    uint32_t mtime;
    uint64_t off, size;      // where the data is in the archive
    struct TarNode *child, *next;
} TarNode;

void lx_tarfs_init(void);
TarNode *lx_tarfs_lookup(const char *linux_path);
TarNode *lx_tarfs_child(const TarNode *dir, const char *name);
ssize_t lx_tarfs_pread(const TarNode *n, void *buf, size_t len, uint64_t off);
