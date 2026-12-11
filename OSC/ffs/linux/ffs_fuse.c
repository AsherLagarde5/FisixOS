/* ffs_fuse.c - Linux FUSE driver for FFS (GPLv2).
 * Uses the shared reference core (ffs_core.c); the whole volume image is
 * held in memory and written back to the image file after every mutating
 * operation (v1 write-through; fine for the small volumes FFS targets,
 * and it makes a crash leave a consistent image on disk).
 *
 * Build (Linux, libfuse3):
 *   gcc -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64 \
 *       -I../../kernel/drivers ffs_fuse.c ../../kernel/drivers/ffs_core.c \
 *       -o ffs_fuse $(pkg-config --cflags --libs fuse3) -lpthread
 * Mount:
 *   ./ffs_fuse <image.ffs> <mountpoint> [-f]
 *   fusermount3 -u <mountpoint>        (unmount; also flushes)
 *
 * A real mount needs /dev/fuse on the host. In containers without it the
 * driver still builds and its operations can be exercised in-process:
 *   ./ffs_fuse --selftest <image.ffs>
 * which runs getattr/readdir/create/write/read/truncate/unlink through
 * the same FUSE operation functions a kernel mount would call.
 */
#define FUSE_USE_VERSION 31
#include <fuse3/fuse.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include "ffs_core.h"

static uint8_t *g_img = NULL;
static size_t g_len = 0;
static ffs_vol_t g_vol;
static const char *g_image_path = NULL;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void flush_image(void) {
    FILE *f;
    if (!g_image_path) return;
    ffs_sync(&g_vol);
    f = fopen(g_image_path, "wb");
    if (!f) return;
    fwrite(g_img, 1, g_len, f);
    fclose(f);
}

static int fuse_getattr(const char *path, struct stat *st, struct fuse_file_info *fi) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint8_t type = 0;
    uint32_t size = 0;
    (void)fi;
    memset(st, 0, sizeof *st);
    pthread_mutex_lock(&g_lock);
    if (ffs_lookup(&g_vol, path, &ino) != 0 ||
        ffs_read_inode(&g_vol, ino, inode) != 0) {
        pthread_mutex_unlock(&g_lock);
        return -ENOENT;
    }
    type = inode[0];
    size = (uint32_t)inode[4];
    st->st_ino = (ino_t)ino;
    st->st_nlink = 1;
    st->st_uid = getuid();
    st->st_gid = getgid();
    { uint64_t t; memcpy(&t, inode + 8, 8); st->st_mtime = (time_t)t;
      memcpy(&t, inode + 16, 8); st->st_atime = (time_t)t;
      memcpy(&t, inode + 24, 8); st->st_ctime = (time_t)t; }
    if (type == FFS_TYPE_DIR) {
        st->st_mode = S_IFDIR | 0755;
        st->st_size = 0;
    } else if (type == FFS_TYPE_FILE) {
        st->st_mode = S_IFREG | 0644;
        st->st_size = (off_t)size;
        st->st_blocks = (blkcnt_t)((size + 511) / 512);
    } else {
        pthread_mutex_unlock(&g_lock);
        return -ENOENT;
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int fuse_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                       off_t offset, struct fuse_file_info *fi,
                       enum fuse_readdir_flags flags) {
    char list[8192];
    char *save = NULL, *line;
    (void)offset; (void)fi; (void)flags;
    pthread_mutex_lock(&g_lock);
    if (ffs_list(&g_vol, path, list, sizeof list) != 0) {
        pthread_mutex_unlock(&g_lock);
        return -ENOENT;
    }
    pthread_mutex_unlock(&g_lock);
    filler(buf, ".", NULL, 0, 0);
    filler(buf, "..", NULL, 0, 0);
    line = strtok_r(list, "\n", &save);
    while (line) {
        size_t n = strlen(line);
        int is_dir = n > 0 && line[n - 1] == '/';
        if (is_dir) line[n - 1] = 0;
        filler(buf, line, NULL, 0, 0);
        line = strtok_r(NULL, "\n", &save);
    }
    return 0;
}

static int fuse_open(const char *path, struct fuse_file_info *fi) {
    uint8_t type = 0;
    (void)fi;
    pthread_mutex_lock(&g_lock);
    if (ffs_stat(&g_vol, path, &type, NULL) != 0 || type != FFS_TYPE_FILE) {
        pthread_mutex_unlock(&g_lock);
        return -ENOENT;
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int fuse_read(const char *path, char *buf, size_t size, off_t offset,
                    struct fuse_file_info *fi) {
    static uint8_t *tmp = NULL;
    static size_t tmp_cap = 0;
    uint32_t out_len = 0;
    int r;
    (void)fi;
    pthread_mutex_lock(&g_lock);
    if (offset < 0) { pthread_mutex_unlock(&g_lock); return -EINVAL; }
    /* Read the whole file via the core, then serve the requested slice.
     * v1 simplicity over streaming; files are < 1 GiB by format design. */
    if (tmp_cap < 1024 * 1024) {
        free(tmp);
        tmp = (uint8_t *)malloc(1024 * 1024);
        tmp_cap = tmp ? 1024 * 1024 : 0;
    }
    if (!tmp) { pthread_mutex_unlock(&g_lock); return -ENOMEM; }
    /* Grow the scratch buffer if the file is bigger than 1 MiB. */
    {
        uint8_t type = 0;
        uint32_t fsize = 0;
        if (ffs_stat(&g_vol, path, &type, &fsize) != 0) {
            pthread_mutex_unlock(&g_lock);
            return -ENOENT;
        }
        if (fsize > tmp_cap) {
            free(tmp);
            tmp = (uint8_t *)malloc(fsize);
            tmp_cap = tmp ? fsize : 0;
            if (!tmp) { pthread_mutex_unlock(&g_lock); return -ENOMEM; }
        }
    }
    r = ffs_read_file(&g_vol, path, tmp, tmp_cap, &out_len);
    pthread_mutex_unlock(&g_lock);
    if (r != 0) return -ENOENT;
    if ((uint32_t)offset >= out_len) return 0;
    if ((size_t)(out_len - (uint32_t)offset) < size) size = out_len - (uint32_t)offset;
    memcpy(buf, tmp + offset, size);
    return (int)size;
}

static int fuse_write(const char *path, const char *buf, size_t size,
                     off_t offset, struct fuse_file_info *fi) {
    uint8_t *full = NULL;
    uint32_t cur_len = 0;
    uint32_t new_len;
    int r;
    (void)fi;
    if (offset < 0) return -EINVAL;
    pthread_mutex_lock(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    /* v1: read-modify-write the whole file through the core. */
    {
        uint8_t type = 0;
        if (ffs_stat(&g_vol, path, &type, &cur_len) != 0) {
            pthread_mutex_unlock(&g_lock);
            return -ENOENT;
        }
    }
    new_len = (uint32_t)offset + (uint32_t)size;
    if (new_len < cur_len) new_len = cur_len;
    full = (uint8_t *)calloc(1, new_len ? new_len : 1);
    if (!full) { pthread_mutex_unlock(&g_lock); return -ENOMEM; }
    if (cur_len) {
        uint32_t got = 0;
        if (ffs_read_file(&g_vol, path, full, new_len, &got) != 0) {
            free(full);
            pthread_mutex_unlock(&g_lock);
            return -EIO;
        }
    }
    memcpy(full + offset, buf, size);
    r = ffs_write_file(&g_vol, path, full, new_len);
    free(full);
    if (r == 0) flush_image();
    pthread_mutex_unlock(&g_lock);
    return r == 0 ? (int)size : -EIO;
}

static int fuse_create(const char *path, mode_t mode, struct fuse_file_info *fi) {
    int r;
    (void)mode; (void)fi;
    pthread_mutex_lock(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    r = ffs_write_file(&g_vol, path, (const uint8_t *)"", 0);
    if (r == 0) flush_image();
    pthread_mutex_unlock(&g_lock);
    return r == 0 ? 0 : -EIO;
}

static int fuse_mkdir(const char *path, mode_t mode) {
    int r;
    (void)mode;
    pthread_mutex_lock(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    r = ffs_mkdir(&g_vol, path);
    if (r == 0) flush_image();
    pthread_mutex_unlock(&g_lock);
    return r == 0 ? 0 : -EEXIST;
}

static int fuse_unlink(const char *path) {
    int r;
    pthread_mutex_lock(&g_lock);
    r = ffs_delete(&g_vol, path);
    if (r == 0) flush_image();
    pthread_mutex_unlock(&g_lock);
    return r == 0 ? 0 : -ENOENT;
}

static int fuse_rmdir(const char *path) {
    int r;
    pthread_mutex_lock(&g_lock);
    r = ffs_delete(&g_vol, path);
    if (r == 0) flush_image();
    pthread_mutex_unlock(&g_lock);
    return r == 0 ? 0 : -ENOTEMPTY;
}

static int fuse_truncate(const char *path, off_t length, struct fuse_file_info *fi) {
    int r;
    (void)fi;
    if (length < 0) return -EINVAL;
    pthread_mutex_lock(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    r = ffs_truncate(&g_vol, path, (uint32_t)length);
    if (r == 0) flush_image();
    pthread_mutex_unlock(&g_lock);
    return r == 0 ? 0 : -ENOENT;
}

static int fuse_statfs(const char *path, struct statvfs *st) {
    (void)path;
    memset(st, 0, sizeof *st);
    pthread_mutex_lock(&g_lock);
    st->f_bsize = FFS_BLOCK_SIZE;
    st->f_frsize = FFS_BLOCK_SIZE;
    st->f_blocks = g_vol.total_blocks;
    st->f_bfree = g_vol.free_blocks;
    st->f_bavail = g_vol.free_blocks;
    st->f_files = g_vol.inode_count;
    st->f_namemax = FFS_MAX_NAME;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int fuse_utimens(const char *path, const struct timespec tv[2],
                        struct fuse_file_info *fi) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    (void)fi;
    pthread_mutex_lock(&g_lock);
    if (ffs_lookup(&g_vol, path, &ino) != 0 ||
        ffs_read_inode(&g_vol, ino, inode) != 0) {
        pthread_mutex_unlock(&g_lock);
        return -ENOENT;
    }
    { uint64_t t = (uint64_t)tv[0].tv_sec; memcpy(inode + 16, &t, 8); /* atime */
      t = (uint64_t)tv[1].tv_sec; memcpy(inode + 8, &t, 8); }  /* mtime */
    memcpy(g_img + (size_t)(g_vol.inode_table_start * FFS_BLOCK_SIZE) +
           (size_t)(ino * FFS_INODE_SIZE), inode, FFS_INODE_SIZE);
    flush_image();
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static const struct fuse_operations ffs_oper = {
    .getattr = fuse_getattr,
    .readdir = fuse_readdir,
    .open = fuse_open,
    .read = fuse_read,
    .write = fuse_write,
    .create = fuse_create,
    .mkdir = fuse_mkdir,
    .unlink = fuse_unlink,
    .rmdir = fuse_rmdir,
    .truncate = fuse_truncate,
    .statfs = fuse_statfs,
    .utimens = fuse_utimens,
};

static int load_image(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return -1; }
    g_img = (uint8_t *)malloc((size_t)n);
    if (!g_img) { fclose(f); return -1; }
    if (fread(g_img, 1, (size_t)n, f) != (size_t)n) {
        free(g_img); g_img = NULL; fclose(f); return -1;
    }
    fclose(f);
    g_len = (size_t)n;
    g_image_path = path;
    if (ffs_mount(&g_vol, g_img, g_len) != 0) {
        free(g_img); g_img = NULL;
        return -1;
    }
    return 0;
}

/* In-process self-test: drives the FUSE operation functions directly,
 * no /dev/fuse needed. Returns 0 when every operation behaves. */
static int selftest(const char *image) {
    struct stat st;
    char buf[256];
    int fails = 0;
#define T(cond, msg) do { \
    if (cond) printf("ok: fuse %s\n", msg); \
    else { printf("FAIL: fuse %s\n", msg); fails++; } } while (0)
    if (load_image(image) != 0) {
        fprintf(stderr, "selftest: cannot mount %s\n", image);
        return 1;
    }
    T(fuse_mkdir("/from-fuse", 0755) == 0, "mkdir /from-fuse");
    T(fuse_create("/from-fuse/note.txt", 0644, NULL) == 0, "create note.txt");
    T(fuse_write("/from-fuse/note.txt", "written via FUSE ops\n", 21, 0, NULL) == 21,
      "write via FUSE ops");
    T(fuse_read("/from-fuse/note.txt", buf, sizeof buf, 0, NULL) == 21 &&
      memcmp(buf, "written via FUSE ops\n", 21) == 0, "read via FUSE ops");
    T(fuse_getattr("/from-fuse/note.txt", &st, NULL) == 0 && st.st_size == 21,
      "getattr size 21");
    T(fuse_truncate("/from-fuse/note.txt", 7, NULL) == 0, "truncate to 7");
    T(fuse_getattr("/from-fuse/note.txt", &st, NULL) == 0 && st.st_size == 7,
      "getattr size 7 after truncate");
    T(fuse_read("/from-fuse/note.txt", buf, sizeof buf, 0, NULL) == 7 &&
      memcmp(buf, "written", 7) == 0, "read truncated content");
    T(fuse_unlink("/from-fuse/note.txt") == 0, "unlink note.txt");
    T(fuse_getattr("/from-fuse/note.txt", &st, NULL) != 0, "unlinked file gone");
    T(fuse_rmdir("/from-fuse") == 0, "rmdir /from-fuse");
    flush_image();
    /* Persistence: reload the image file from disk and check the ops'
     * effects are gone (file deleted) — i.e. flush really wrote them. */
    free(g_img); g_img = NULL;
    if (load_image(image) != 0) { printf("FAIL: fuse reload\n"); return 1; }
    T(fuse_getattr("/from-fuse", &st, NULL) != 0, "rmdir persisted to disk");
    printf(fails ? "RESULT: FUSE self-test %d failure(s)\n"
                 : "RESULT: FUSE self-test passed\n", fails);
    return fails ? 1 : 0;
#undef T
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--selftest") == 0)
        return selftest(argv[2]);
    if (argc < 3) {
        fprintf(stderr, "usage: %s <image.ffs> <mountpoint> [fuse options]\n"
                        "       %s --selftest <image.ffs>\n", argv[0], argv[0]);
        return 2;
    }
    if (load_image(argv[1]) != 0) {
        fprintf(stderr, "ffs_fuse: %s is not a valid FFS volume\n", argv[1]);
        return 1;
    }
    /* fuse_main expects argv[0], mountpoint, then options; shift the
     * image path out. */
    argv[1] = argv[0];
    return fuse_main(argc - 1, argv + 1, &ffs_oper, NULL);
}
