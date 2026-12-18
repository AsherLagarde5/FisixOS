/* FFS core implementation. See ffs_core.h and docs/FFS.md.
 * All on-disk integers are little-endian and accessed byte-wise, so this
 * code is correct regardless of host endianness or struct packing.
 */
#include "ffs_core.h"
#include <string.h>

uint64_t ffs_now_seconds = 0;

static uint8_t g_scratch[FFS_BLOCK_SIZE];

/* ---- little-endian accessors ---- */
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32));
}

/* ---- CRC32 (IEEE) ---- */
uint32_t ffs_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu, i;
    size_t n;
    for (n = 0; n < len; n++) {
        crc ^= data[n];
        for (i = 0; i < 8; i++)
            crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

/* ---- superblock ---- */
#define SB_MAGIC 0
#define SB_VERSION 8
#define SB_BLOCK_SIZE 12
#define SB_TOTAL_BLOCKS 16
#define SB_INODE_COUNT 24
#define SB_INODE_TABLE_START 32
#define SB_INODE_TABLE_BLOCKS 40
#define SB_BITMAP_START 48
#define SB_BITMAP_BLOCKS 56
#define SB_DATA_START 64
#define SB_ROOT_INODE 72
#define SB_FREE_BLOCKS 80
#define SB_LABEL 88
#define SB_UUID 120
#define SB_FLAGS 136
#define SB_GENERATION 140
#define SB_CRC32 144

static uint8_t *blk(ffs_vol_t *v, uint64_t b) {
    return v->img + (size_t)(b * FFS_BLOCK_SIZE);
}
static void write_superblock(ffs_vol_t *v, uint32_t flags, uint32_t generation) {
    uint8_t *sb = v->img;
    uint8_t uuid[16];
    memcpy(uuid, sb + SB_UUID, 16); /* preserved across re-writes */
    memset(sb, 0, 512);
    memcpy(sb + SB_MAGIC, FFS_MAGIC, 8);
    wr32(sb + SB_VERSION, FFS_VERSION);
    wr32(sb + SB_BLOCK_SIZE, FFS_BLOCK_SIZE);
    wr64(sb + SB_TOTAL_BLOCKS, v->total_blocks);
    wr64(sb + SB_INODE_COUNT, v->inode_count);
    wr64(sb + SB_INODE_TABLE_START, v->inode_table_start);
    wr64(sb + SB_INODE_TABLE_BLOCKS, v->inode_table_blocks);
    wr64(sb + SB_BITMAP_START, v->bitmap_start);
    wr64(sb + SB_BITMAP_BLOCKS, v->bitmap_blocks);
    wr64(sb + SB_DATA_START, v->data_start);
    wr64(sb + SB_ROOT_INODE, 1);
    wr64(sb + SB_FREE_BLOCKS, v->free_blocks);
    memcpy(sb + SB_LABEL, v->label, 32);
    memcpy(sb + SB_UUID, uuid, 16);
    wr32(sb + SB_FLAGS, flags);
    wr32(sb + SB_GENERATION, generation);
    wr32(sb + SB_CRC32, 0);
    wr32(sb + SB_CRC32, ffs_crc32(sb, 512));
}

int ffs_format(uint8_t *img, size_t len, const char *label) {
    ffs_vol_t v;
    uint64_t total, bitmap_blocks, inode_count, inode_table_blocks, data_start;
    uint64_t b, i;
    uint8_t *sb;
    if (!img || len < (size_t)FFS_MIN_BLOCKS * FFS_BLOCK_SIZE) return -1;
    if (len % FFS_BLOCK_SIZE) return -1;
    total = (uint64_t)(len / FFS_BLOCK_SIZE);
    bitmap_blocks = (total + FFS_BLOCK_SIZE * 8 - 1) / (FFS_BLOCK_SIZE * 8);
    inode_count = total / 16;
    if (inode_count < 64) inode_count = 64;
    inode_table_blocks = (inode_count * FFS_INODE_SIZE + FFS_BLOCK_SIZE - 1) / FFS_BLOCK_SIZE;
    data_start = 1 + bitmap_blocks + inode_table_blocks;
    if (data_start >= total) return -1;
    memset(img, 0, len);
    memset(&v, 0, sizeof v);
    v.img = img; v.len = len;
    v.total_blocks = total; v.inode_count = inode_count;
    v.inode_table_start = 1 + bitmap_blocks;
    v.inode_table_blocks = inode_table_blocks;
    v.bitmap_start = 1; v.bitmap_blocks = bitmap_blocks;
    v.data_start = data_start;
    v.free_blocks = total - data_start - 1; /* root dir block */
    if (label) {
        size_t n = strlen(label);
        if (n > 32) n = 32;
        memcpy(v.label, label, n);
    }
    /* Mark superblock, bitmap, inode table and root data block used. */
    for (b = 0; b <= data_start; b++) {
        uint8_t *bm = blk(&v, v.bitmap_start + b / (FFS_BLOCK_SIZE * 8));
        bm[(b / 8) % FFS_BLOCK_SIZE] |= (uint8_t)(1u << (b % 8));
    }
    /* Deterministic volume UUID: CRC32-based, stable for a given size.
     * Host tools overwrite it with a random UUID after format. */
    sb = img;
    for (i = 0; i < 16; i++)
        sb[SB_UUID + i] = (uint8_t)(ffs_crc32((const uint8_t *)&total, 8) >> ((i % 4) * 8));
    write_superblock(&v, 1, 0);
    /* Root inode (1): directory, one block, "." and ".." */
    {
        uint8_t *ino = img + (size_t)(v.inode_table_start * FFS_BLOCK_SIZE) + FFS_INODE_SIZE;
        uint8_t *dir = blk(&v, data_start);
        memset(ino, 0, FFS_INODE_SIZE);
        ino[0] = FFS_TYPE_DIR;
        wr32(ino + 4, 128); /* size = 2 entries */
        wr64(ino + 8, ffs_now_seconds);
        wr64(ino + 16, ffs_now_seconds);
        wr64(ino + 24, ffs_now_seconds);
        wr32(ino + 32, 1);
        wr32(ino + 36, 0040755u);
        wr64(ino + 40, data_start);
        memset(dir, 0, FFS_BLOCK_SIZE);
        wr64(dir + 0, 1); dir[8] = FFS_TYPE_DIR; dir[9] = 1; dir[16] = '.';
        wr64(dir + 64, 1); dir[72] = FFS_TYPE_DIR; dir[73] = 2;
        dir[80] = '.'; dir[81] = '.';
    }
    return 0;
}

int ffs_mount(ffs_vol_t *vol, uint8_t *img, size_t len) {
    const uint8_t *sb;
    uint32_t want_crc, got_crc;
    uint8_t tmp[512];
    if (!vol || !img || len < FFS_BLOCK_SIZE) return -1;
    sb = img;
    if (memcmp(sb + SB_MAGIC, FFS_MAGIC, 8) != 0) return -1;
    if (rd32(sb + SB_VERSION) != FFS_VERSION) return -1;
    if (rd32(sb + SB_BLOCK_SIZE) != FFS_BLOCK_SIZE) return -1;
    memcpy(tmp, sb, 512);
    got_crc = rd32(tmp + SB_CRC32);
    wr32(tmp + SB_CRC32, 0);
    want_crc = ffs_crc32(tmp, 512);
    if (want_crc != got_crc) return -1;
    memset(vol, 0, sizeof *vol);
    vol->img = img; vol->len = len;
    vol->total_blocks = rd64(sb + SB_TOTAL_BLOCKS);
    vol->inode_count = rd64(sb + SB_INODE_COUNT);
    vol->inode_table_start = rd64(sb + SB_INODE_TABLE_START);
    vol->inode_table_blocks = rd64(sb + SB_INODE_TABLE_BLOCKS);
    vol->bitmap_start = rd64(sb + SB_BITMAP_START);
    vol->bitmap_blocks = rd64(sb + SB_BITMAP_BLOCKS);
    vol->data_start = rd64(sb + SB_DATA_START);
    vol->free_blocks = rd64(sb + SB_FREE_BLOCKS);
    memcpy(vol->label, sb + SB_LABEL, 32);
    vol->label[32] = 0;
    if (vol->total_blocks == 0 ||
        vol->total_blocks * FFS_BLOCK_SIZE > len ||
        vol->inode_table_start + vol->inode_table_blocks > vol->data_start ||
        vol->data_start >= vol->total_blocks ||
        rd64(sb + SB_ROOT_INODE) != 1)
        return -1;
    return 0;
}

int ffs_sync(ffs_vol_t *vol) {
    uint64_t b, free = 0;
    uint32_t gen;
    uint8_t *sb;
    if (!vol) return -1;
    for (b = 0; b < vol->total_blocks; b++) {
        const uint8_t *bm = blk(vol, vol->bitmap_start + b / (FFS_BLOCK_SIZE * 8));
        if (!(bm[(b / 8) % FFS_BLOCK_SIZE] & (uint8_t)(1u << (b % 8)))) free++;
    }
    vol->free_blocks = free;
    sb = vol->img;
    gen = rd32(sb + SB_GENERATION) + 1;
    /* Preserve the label/uuid already in the image. */
    memcpy(vol->label, sb + SB_LABEL, 32);
    vol->label[32] = 0;
    write_superblock(vol, 1, gen);
    return 0;
}

/* ---- bitmap ---- */
static int bitmap_test(ffs_vol_t *v, uint64_t b) {
    const uint8_t *bm = blk(v, v->bitmap_start + b / (FFS_BLOCK_SIZE * 8));
    return (bm[(b / 8) % FFS_BLOCK_SIZE] >> (b % 8)) & 1;
}
static void bitmap_set(ffs_vol_t *v, uint64_t b, int used) {
    uint8_t *bm = blk(v, v->bitmap_start + b / (FFS_BLOCK_SIZE * 8));
    if (used) bm[(b / 8) % FFS_BLOCK_SIZE] |= (uint8_t)(1u << (b % 8));
    else bm[(b / 8) % FFS_BLOCK_SIZE] &= (uint8_t)~(1u << (b % 8));
}
static int alloc_block(ffs_vol_t *v, uint64_t *out) {
    uint64_t b;
    for (b = v->data_start; b < v->total_blocks; b++) {
        if (!bitmap_test(v, b)) {
            bitmap_set(v, b, 1);
            memset(blk(v, b), 0, FFS_BLOCK_SIZE);
            *out = b;
            return 0;
        }
    }
    return -1;
}
static void free_block(ffs_vol_t *v, uint64_t b) {
    if (b >= v->data_start && b < v->total_blocks) bitmap_set(v, b, 0);
}

/* ---- inodes ---- */
static uint8_t *inode_ptr(ffs_vol_t *v, uint64_t ino) {
    return v->img + (size_t)(v->inode_table_start * FFS_BLOCK_SIZE) +
           (size_t)(ino * FFS_INODE_SIZE);
}
int ffs_read_inode(ffs_vol_t *v, uint64_t ino, uint8_t *inode_out) {
    if (!v || ino == 0 || ino >= v->inode_count || !inode_out) return -1;
    memcpy(inode_out, inode_ptr(v, ino), FFS_INODE_SIZE);
    return 0;
}
static void write_inode(ffs_vol_t *v, uint64_t ino, const uint8_t *inode) {
    memcpy(inode_ptr(v, ino), inode, FFS_INODE_SIZE);
}
static int alloc_inode(ffs_vol_t *v, uint8_t type, uint32_t mode, uint64_t *out) {
    uint64_t i;
    uint8_t ino[FFS_INODE_SIZE];
    for (i = 1; i < v->inode_count; i++) {
        if (inode_ptr(v, i)[0] == FFS_TYPE_FREE) {
            memset(ino, 0, sizeof ino);
            ino[0] = type;
            wr64(ino + 8, ffs_now_seconds);
            wr64(ino + 16, ffs_now_seconds);
            wr64(ino + 24, ffs_now_seconds);
            wr32(ino + 32, 1);
            wr32(ino + 36, mode);
            write_inode(v, i, ino);
            *out = i;
            return 0;
        }
    }
    return -1;
}

/* ---- block mapping ---- */
static int map_block(ffs_vol_t *v, uint8_t *inode, uint64_t logical,
                     int allocate, uint64_t *out) {
    uint64_t phys;
    if (logical < FFS_DIRECT_COUNT) {
        phys = rd64(inode + 40 + logical * 8);
        if (!phys && allocate) {
            if (alloc_block(v, &phys) != 0) return -1;
            wr64(inode + 40 + logical * 8, phys);
        }
        *out = phys;
        return 0;
    }
    if (logical < FFS_DIRECT_COUNT + FFS_PTRS_PER_BLOCK) {
        uint64_t ind = rd64(inode + 104);
        uint64_t idx = logical - FFS_DIRECT_COUNT;
        if (!ind) {
            if (!allocate) { *out = 0; return 0; }
            if (alloc_block(v, &ind) != 0) return -1;
            wr64(inode + 104, ind);
        }
        memcpy(g_scratch, blk(v, ind), FFS_BLOCK_SIZE);
        phys = rd64(g_scratch + idx * 8);
        if (!phys && allocate) {
            if (alloc_block(v, &phys) != 0) return -1;
            wr64(g_scratch + idx * 8, phys);
            memcpy(blk(v, ind), g_scratch, FFS_BLOCK_SIZE);
        }
        *out = phys;
        return 0;
    }
    {
        uint64_t dbl = rd64(inode + 112);
        uint64_t rem = logical - FFS_DIRECT_COUNT - FFS_PTRS_PER_BLOCK;
        uint64_t outer = rem / FFS_PTRS_PER_BLOCK;
        uint64_t inner = rem % FFS_PTRS_PER_BLOCK;
        uint64_t ind;
        if (rem >= (uint64_t)FFS_PTRS_PER_BLOCK * FFS_PTRS_PER_BLOCK) return -1;
        if (!dbl) {
            if (!allocate) { *out = 0; return 0; }
            if (alloc_block(v, &dbl) != 0) return -1;
            wr64(inode + 112, dbl);
        }
        memcpy(g_scratch, blk(v, dbl), FFS_BLOCK_SIZE);
        ind = rd64(g_scratch + outer * 8);
        if (!ind) {
            uint8_t tmp[FFS_BLOCK_SIZE];
            if (!allocate) { *out = 0; return 0; }
            if (alloc_block(v, &ind) != 0) return -1;
            wr64(g_scratch + outer * 8, ind);
            memcpy(blk(v, dbl), g_scratch, FFS_BLOCK_SIZE);
            memset(tmp, 0, sizeof tmp);
            memcpy(blk(v, ind), tmp, FFS_BLOCK_SIZE);
        }
        memcpy(g_scratch, blk(v, ind), FFS_BLOCK_SIZE);
        phys = rd64(g_scratch + inner * 8);
        if (!phys && allocate) {
            if (alloc_block(v, &phys) != 0) return -1;
            wr64(g_scratch + inner * 8, phys);
            memcpy(blk(v, ind), g_scratch, FFS_BLOCK_SIZE);
        }
        *out = phys;
        return 0;
    }
}

/* Clear the mapping entry for logical block `logical` (used when
 * truncating: the data block is freed and the pointer must not dangle). */
static void clear_map_entry(ffs_vol_t *v, uint8_t *inode, uint64_t logical) {
    if (logical < FFS_DIRECT_COUNT) {
        wr64(inode + 40 + logical * 8, 0);
        return;
    }
    if (logical < FFS_DIRECT_COUNT + FFS_PTRS_PER_BLOCK) {
        uint64_t ind = rd64(inode + 104);
        if (!ind) return;
        memcpy(g_scratch, blk(v, ind), FFS_BLOCK_SIZE);
        wr64(g_scratch + (logical - FFS_DIRECT_COUNT) * 8, 0);
        memcpy(blk(v, ind), g_scratch, FFS_BLOCK_SIZE);
        return;
    }
    {
        uint64_t dbl = rd64(inode + 112);
        uint64_t rem = logical - FFS_DIRECT_COUNT - FFS_PTRS_PER_BLOCK;
        uint64_t outer = rem / FFS_PTRS_PER_BLOCK;
        uint64_t inner = rem % FFS_PTRS_PER_BLOCK;
        uint64_t ind;
        if (!dbl) return;
        memcpy(g_scratch, blk(v, dbl), FFS_BLOCK_SIZE);
        ind = rd64(g_scratch + outer * 8);
        if (!ind) return;
        memcpy(g_scratch, blk(v, ind), FFS_BLOCK_SIZE);
        wr64(g_scratch + inner * 8, 0);
        memcpy(blk(v, ind), g_scratch, FFS_BLOCK_SIZE);
    }
}

/* Free every data block of an inode (but not the inode itself). */
static void free_inode_blocks(ffs_vol_t *v, uint8_t *inode) {
    uint64_t i, nblocks;
    uint32_t size = rd32(inode + 4);
    nblocks = (size + FFS_BLOCK_SIZE - 1) / FFS_BLOCK_SIZE;
    /* Also free blocks mapped beyond size (paranoia: none in v1). */
    for (i = 0; i < nblocks && i < FFS_MAX_BLOCKS_PER_FILE; i++) {
        uint64_t phys = 0;
        uint8_t copy[FFS_INODE_SIZE];
        memcpy(copy, inode, sizeof copy);
        if (map_block(v, copy, i, 0, &phys) == 0 && phys) free_block(v, phys);
    }
    /* Free the indirect blocks themselves. */
    {
        uint64_t ind = rd64(inode + 104);
        uint64_t dbl = rd64(inode + 112);
        if (ind) free_block(v, ind);
        if (dbl) {
            uint64_t j;
            memcpy(g_scratch, blk(v, dbl), FFS_BLOCK_SIZE);
            for (j = 0; j < FFS_PTRS_PER_BLOCK; j++) {
                uint64_t sub = rd64(g_scratch + j * 8);
                if (sub) free_block(v, sub);
            }
            free_block(v, dbl);
        }
    }
    memset(inode + 40, 0, 8 * FFS_DIRECT_COUNT + 16);
}

/* ---- directories ---- */
static int name_ok(const char *name, size_t len) {
    size_t i;
    if (len == 0 || len > FFS_MAX_NAME) return 0;
    if (len == 1 && name[0] == '.') return 0;
    if (len == 2 && name[0] == '.' && name[1] == '.') return 0;
    for (i = 0; i < len; i++)
        if (name[i] == '/' || name[i] == 0) return 0;
    return 1;
}

/* Find an entry in a directory. Returns 0 and fills *ino_out, and
 * optionally blk_out/slot_out (block number + entry index in that block).
 * Returns -2 if not found. */
static int dir_find(ffs_vol_t *v, uint64_t dir_ino, const char *name, size_t nlen,
                    uint64_t *ino_out, uint64_t *blk_out, uint64_t *slot_out) {
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t size, nentries, i;
    if (ffs_read_inode(v, dir_ino, inode) != 0) return -1;
    if (inode[0] != FFS_TYPE_DIR) return -1;
    size = rd32(inode + 4);
    nentries = size / FFS_DIRENT_SIZE;
    for (i = 0; i < nentries; i++) {
        uint64_t logical = (i * FFS_DIRENT_SIZE) / FFS_BLOCK_SIZE;
        uint64_t phys = 0;
        const uint8_t *e;
        if (map_block(v, inode, logical, 0, &phys) != 0 || !phys) continue;
        e = blk(v, phys) + (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE;
        if (rd64(e) == 0) continue;
        if (e[9] == nlen && memcmp(e + 16, name, nlen) == 0) {
            if (ino_out) *ino_out = rd64(e);
            if (blk_out) *blk_out = phys;
            if (slot_out) *slot_out = (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE / FFS_DIRENT_SIZE;
            return 0;
        }
    }
    return -2;
}

static int dir_add(ffs_vol_t *v, uint64_t dir_ino, const char *name, size_t nlen,
                   uint64_t child_ino, uint8_t type) {
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t size, nentries, i;
    if (ffs_read_inode(v, dir_ino, inode) != 0) return -1;
    size = rd32(inode + 4);
    nentries = size / FFS_DIRENT_SIZE;
    for (i = 0; i <= nentries; i++) {
        uint64_t logical = (i * FFS_DIRENT_SIZE) / FFS_BLOCK_SIZE;
        uint64_t phys = 0;
        uint8_t *e;
        if (i == nentries) {
            /* Need a new slot: grow the directory by one entry. */
            if (map_block(v, inode, logical, 1, &phys) != 0 || !phys) return -1;
            wr32(inode + 4, size + FFS_DIRENT_SIZE);
            wr64(inode + 8, ffs_now_seconds);
            write_inode(v, dir_ino, inode);
        } else {
            if (map_block(v, inode, logical, 0, &phys) != 0 || !phys) continue;
        }
        e = blk(v, phys) + (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE;
        if (rd64(e) != 0) continue;
        memset(e, 0, FFS_DIRENT_SIZE);
        wr64(e, child_ino);
        e[8] = type;
        e[9] = (uint8_t)nlen;
        memcpy(e + 16, name, nlen);
        return 0;
    }
    return -1;
}

static int dir_remove(ffs_vol_t *v, uint64_t dir_ino, const char *name, size_t nlen) {
    uint64_t blkno = 0, slot = 0;
    int r = dir_find(v, dir_ino, name, nlen, 0, &blkno, &slot);
    uint8_t *e;
    if (r != 0) return r;
    e = blk(v, blkno) + slot * FFS_DIRENT_SIZE;
    memset(e, 0, FFS_DIRENT_SIZE);
    return 0;
}

/* Split path into components. Returns the parent directory inode and the
 * final component in name_out (nlen_out). Path must be absolute. */
static int walk_parent(ffs_vol_t *v, const char *path,
                       uint64_t *parent_out, char *name_out, size_t *nlen_out) {
    uint64_t cur = 1;
    const char *p = path;
    char comp[FFS_MAX_NAME + 1];
    if (!path || path[0] != '/') return -1;
    p++;
    while (1) {
        const char *slash;
        size_t len;
        uint64_t next = 0;
        int r;
        while (*p == '/') p++;
        if (*p == 0) return -1; /* path is a directory itself */
        slash = strchr(p, '/');
        len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0) return -1;
        if (len > FFS_MAX_NAME) return -1;
        if (!slash) {
            /* Final component. */
            if (!name_ok(p, len)) return -1;
            memcpy(name_out, p, len);
            name_out[len] = 0;
            *nlen_out = len;
            *parent_out = cur;
            return 0;
        }
        memcpy(comp, p, len);
        comp[len] = 0;
        if (len == 1 && comp[0] == '.') { p = slash + 1; continue; }
        r = dir_find(v, cur, comp, len, &next, 0, 0);
        if (r != 0) return -2;
        {
            uint8_t inode[FFS_INODE_SIZE];
            if (ffs_read_inode(v, next, inode) != 0) return -1;
            if (inode[0] != FFS_TYPE_DIR) return -1;
        }
        cur = next;
        p = slash + 1;
    }
}

int ffs_lookup(ffs_vol_t *vol, const char *path, uint64_t *ino_out) {
    uint64_t parent = 0, ino = 0;
    char name[FFS_MAX_NAME + 1];
    size_t nlen = 0;
    int r;
    if (!vol || !path || !ino_out) return -1;
    if (path[0] == '/' && path[1] == 0) { *ino_out = 1; return 0; }
    r = walk_parent(vol, path, &parent, name, &nlen);
    if (r != 0) return r;
    r = dir_find(vol, parent, name, nlen, &ino, 0, 0);
    if (r != 0) return r;
    *ino_out = ino;
    return 0;
}

int ffs_mkdir(ffs_vol_t *vol, const char *path) {
    uint64_t parent = 0, ino = 0, data = 0;
    char name[FFS_MAX_NAME + 1];
    size_t nlen = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint8_t *dir;
    int r;
    if (!vol || !path) return -1;
    r = walk_parent(vol, path, &parent, name, &nlen);
    if (r != 0) return r;
    if (dir_find(vol, parent, name, nlen, 0, 0, 0) == 0) return -1; /* exists */
    if (alloc_inode(vol, FFS_TYPE_DIR, 0040755u, &ino) != 0) return -1;
    if (alloc_block(vol, &data) != 0) return -1;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    wr32(inode + 4, 128);
    wr64(inode + 40, data);
    write_inode(vol, ino, inode);
    dir = blk(vol, data);
    memset(dir, 0, FFS_BLOCK_SIZE);
    wr64(dir + 0, ino); dir[8] = FFS_TYPE_DIR; dir[9] = 1; dir[16] = '.';
    wr64(dir + 64, parent); dir[72] = FFS_TYPE_DIR; dir[73] = 2;
    dir[80] = '.'; dir[81] = '.';
    return dir_add(vol, parent, name, nlen, ino, FFS_TYPE_DIR);
}

int ffs_write_file(ffs_vol_t *vol, const char *path,
                   const uint8_t *data, uint32_t len) {
    uint64_t parent = 0, ino = 0;
    char name[FFS_MAX_NAME + 1];
    size_t nlen = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t off = 0;
    int r, exists;
    if (!vol || !path || (!data && len)) return -1;
    if (len > FFS_MAX_BLOCKS_PER_FILE * FFS_BLOCK_SIZE) return -1;
    r = walk_parent(vol, path, &parent, name, &nlen);
    if (r != 0) return r;
    exists = (dir_find(vol, parent, name, nlen, &ino, 0, 0) == 0);
    if (exists) {
        if (ffs_read_inode(vol, ino, inode) != 0) return -1;
        if (inode[0] != FFS_TYPE_FILE) return -1;
        free_inode_blocks(vol, inode);
        wr32(inode + 4, 0);
        write_inode(vol, ino, inode);
    } else {
        if (alloc_inode(vol, FFS_TYPE_FILE, 0100644u, &ino) != 0) return -1;
        if (dir_add(vol, parent, name, nlen, ino, FFS_TYPE_FILE) != 0) {
            memset(inode_ptr(vol, ino), 0, FFS_INODE_SIZE);
            return -1;
        }
        if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    }
    while (off < len) {
        uint64_t logical = off / FFS_BLOCK_SIZE;
        uint64_t phys = 0;
        uint32_t chunk = len - off;
        if (chunk > FFS_BLOCK_SIZE) chunk = FFS_BLOCK_SIZE;
        if (map_block(vol, inode, logical, 1, &phys) != 0 || !phys) return -1;
        memcpy(blk(vol, phys), data + off, chunk);
        if (chunk < FFS_BLOCK_SIZE)
            memset(blk(vol, phys) + chunk, 0, FFS_BLOCK_SIZE - chunk);
        off += chunk;
    }
    wr32(inode + 4, len);
    wr64(inode + 8, ffs_now_seconds);
    wr64(inode + 16, ffs_now_seconds);
    write_inode(vol, ino, inode);
    return 0;
}

int ffs_read_file(ffs_vol_t *vol, const char *path,
                  uint8_t *out, size_t out_cap, uint32_t *out_len) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t size, off = 0;
    int r;
    /* Zero the out-param first (same as vfs_read): on any failure
       return below the caller must see 0 bytes, not whatever stale
       value it happened to pass in. */
    if (out_len) *out_len = 0;
    if (!vol || !path || !out) return -1;
    r = ffs_lookup(vol, path, &ino);
    if (r != 0) return r;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    if (inode[0] != FFS_TYPE_FILE) return -1;
    size = rd32(inode + 4);
    if (size > out_cap) return -1;
    while (off < size) {
        uint64_t logical = off / FFS_BLOCK_SIZE;
        uint64_t phys = 0;
        uint32_t chunk = size - off;
        if (chunk > FFS_BLOCK_SIZE) chunk = FFS_BLOCK_SIZE;
        if (map_block(vol, inode, logical, 0, &phys) != 0) return -1;
        if (phys) memcpy(out + off, blk(vol, phys), chunk);
        else memset(out + off, 0, chunk);
        off += chunk;
    }
    if (out_len) *out_len = size;
    return 0;
}

int ffs_list(ffs_vol_t *vol, const char *path, char *out, size_t out_cap) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t size, nentries, i;
    size_t used = 0;
    int r;
    if (!vol || !path || !out || out_cap == 0) return -1;
    out[0] = 0;
    r = ffs_lookup(vol, path, &ino);
    if (r != 0) return r;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    if (inode[0] != FFS_TYPE_DIR) return -1;
    size = rd32(inode + 4);
    nentries = size / FFS_DIRENT_SIZE;
    for (i = 0; i < nentries; i++) {
        uint64_t logical = (i * FFS_DIRENT_SIZE) / FFS_BLOCK_SIZE;
        uint64_t phys = 0;
        const uint8_t *e;
        size_t k;
        if (map_block(vol, inode, logical, 0, &phys) != 0 || !phys) continue;
        e = blk(vol, phys) + (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE;
        if (rd64(e) == 0) continue;
        if (e[9] == 1 && e[16] == '.') continue;
        if (e[9] == 2 && e[16] == '.' && e[17] == '.') continue;
        for (k = 0; k < e[9] && used + 1 < out_cap; k++)
            out[used++] = (char)e[16 + k];
        if (e[8] == FFS_TYPE_DIR && used + 1 < out_cap) out[used++] = '/';
        if (used + 1 < out_cap) out[used++] = '\n';
        out[used] = 0;
    }
    return 0;
}

int ffs_delete(ffs_vol_t *vol, const char *path) {
    uint64_t parent = 0, ino = 0;
    char name[FFS_MAX_NAME + 1];
    size_t nlen = 0;
    uint8_t inode[FFS_INODE_SIZE];
    int r;
    if (!vol || !path) return -1;
    if (path[0] == '/' && path[1] == 0) return -1; /* never delete root */
    r = walk_parent(vol, path, &parent, name, &nlen);
    if (r != 0) return r;
    r = dir_find(vol, parent, name, nlen, &ino, 0, 0);
    if (r != 0) return r;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    if (inode[0] == FFS_TYPE_DIR) {
        /* Empty means only "." and ".." remain; size is not a reliable
         * test because deleting an entry leaves a free slot behind. */
        uint32_t size = rd32(inode + 4);
        uint32_t nentries = size / FFS_DIRENT_SIZE;
        uint32_t i;
        for (i = 0; i < nentries; i++) {
            uint64_t logical = (i * FFS_DIRENT_SIZE) / FFS_BLOCK_SIZE;
            uint64_t phys = 0;
            const uint8_t *e;
            uint8_t copy[FFS_INODE_SIZE];
            memcpy(copy, inode, sizeof copy);
            if (map_block(vol, copy, logical, 0, &phys) != 0 || !phys) continue;
            e = blk(vol, phys) + (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE;
            if (rd64(e) == 0) continue;
            if (e[9] == 1 && e[16] == '.') continue;
            if (e[9] == 2 && e[16] == '.' && e[17] == '.') continue;
            return -1; /* still has a real entry */
        }
    } else if (inode[0] != FFS_TYPE_FILE) {
        return -1;
    }
    free_inode_blocks(vol, inode);
    memset(inode_ptr(vol, ino), 0, FFS_INODE_SIZE);
    return dir_remove(vol, parent, name, nlen);
}

int ffs_truncate(ffs_vol_t *vol, const char *path, uint32_t size) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t old_size, i, nblocks_old, nblocks_new;
    int r;
    if (!vol || !path) return -1;
    r = ffs_lookup(vol, path, &ino);
    if (r != 0) return r;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    if (inode[0] != FFS_TYPE_FILE) return -1;
    old_size = rd32(inode + 4);
    if (size == old_size) return 0;
    if (size > old_size) {
        /* Extending: zero-fill is implicit (holes read as zero); just
         * record the new size. No blocks are allocated until written. */
        wr32(inode + 4, size);
        wr64(inode + 8, ffs_now_seconds);
        write_inode(vol, ino, inode);
        return 0;
    }
    nblocks_old = (old_size + FFS_BLOCK_SIZE - 1) / FFS_BLOCK_SIZE;
    nblocks_new = (size + FFS_BLOCK_SIZE - 1) / FFS_BLOCK_SIZE;
    for (i = nblocks_new; i < nblocks_old; i++) {
        uint64_t phys = 0;
        uint8_t copy[FFS_INODE_SIZE];
        memcpy(copy, inode, sizeof copy);
        if (map_block(vol, copy, i, 0, &phys) == 0 && phys) free_block(vol, phys);
        clear_map_entry(vol, inode, i);
    }
    /* If we dropped below the indirect ranges, free the pointer blocks. */
    if (nblocks_new <= FFS_DIRECT_COUNT) {
        uint64_t ind = rd64(inode + 104), dbl = rd64(inode + 112);
        if (ind) free_block(vol, ind);
        if (dbl) {
            uint64_t j;
            memcpy(g_scratch, blk(vol, dbl), FFS_BLOCK_SIZE);
            for (j = 0; j < FFS_PTRS_PER_BLOCK; j++) {
                uint64_t sub = rd64(g_scratch + j * 8);
                if (sub) free_block(vol, sub);
            }
            free_block(vol, dbl);
        }
        wr64(inode + 104, 0);
        wr64(inode + 112, 0);
    } else if (nblocks_new <= FFS_DIRECT_COUNT + FFS_PTRS_PER_BLOCK) {
        uint64_t dbl = rd64(inode + 112);
        if (dbl) {
            uint64_t j;
            memcpy(g_scratch, blk(vol, dbl), FFS_BLOCK_SIZE);
            for (j = 0; j < FFS_PTRS_PER_BLOCK; j++) {
                uint64_t sub = rd64(g_scratch + j * 8);
                if (sub) free_block(vol, sub);
            }
            free_block(vol, dbl);
        }
        wr64(inode + 112, 0);
    }
    /* Zero the tail of the last partial block. */
    if (size % FFS_BLOCK_SIZE && nblocks_new > 0) {
        uint64_t phys = 0;
        if (map_block(vol, inode, nblocks_new - 1, 0, &phys) == 0 && phys)
            memset(blk(vol, phys) + (size % FFS_BLOCK_SIZE), 0,
                   FFS_BLOCK_SIZE - (size % FFS_BLOCK_SIZE));
    }
    wr32(inode + 4, size);
    wr64(inode + 8, ffs_now_seconds);
    write_inode(vol, ino, inode);
    return 0;
}

int ffs_rename(ffs_vol_t *vol, const char *old_path, const char *new_path) {
    uint64_t old_parent = 0, new_parent = 0, ino = 0;
    char old_name[FFS_MAX_NAME + 1], new_name[FFS_MAX_NAME + 1];
    size_t old_nlen = 0, new_nlen = 0;
    uint8_t inode[FFS_INODE_SIZE];
    int r;
    if (!vol || !old_path || !new_path) return -1;
    r = walk_parent(vol, old_path, &old_parent, old_name, &old_nlen);
    if (r != 0) return r;
    r = walk_parent(vol, new_path, &new_parent, new_name, &new_nlen);
    if (r != 0) return r;
    r = dir_find(vol, old_parent, old_name, old_nlen, &ino, 0, 0);
    if (r != 0) return r;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    if (inode[0] != FFS_TYPE_FILE) return -1; /* dirs: see header */
    if (dir_find(vol, new_parent, new_name, new_nlen, 0, 0, 0) == 0) return -1;
    /* Directory entry first in the new parent, then remove the old one.
     * A crash between the two leaves two names for one file (safe: the
     * inode and data are untouched either way). */
    if (dir_add(vol, new_parent, new_name, new_nlen, ino, FFS_TYPE_FILE) != 0)
        return -1;
    return dir_remove(vol, old_parent, old_name, old_nlen);
}

int ffs_stat(ffs_vol_t *vol, const char *path,
             uint8_t *type_out, uint32_t *size_out) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    int r;
    if (!vol || !path) return -1;
    r = ffs_lookup(vol, path, &ino);
    if (r != 0) return r;
    if (ffs_read_inode(vol, ino, inode) != 0) return -1;
    if (type_out) *type_out = inode[0];
    if (size_out) *size_out = rd32(inode + 4);
    return 0;
}
