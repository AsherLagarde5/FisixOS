/* ffs_winfsp.c - Windows driver for FFS via WinFsp (GPLv2).
 *
 * Chosen path: WinFsp (https://winfsp.dev), NOT a native kernel-mode
 * filesystem driver. A kernel driver would need the Windows Driver Kit,
 * kernel debugging, and a code-signing certificate to load on a normal
 * machine; WinFsp gives a normal user-mode process that implements the
 * FFS operations on top of the shared reference core (ffs_core.c) and
 * presents the volume as a drive letter. That is the path real
 * third-party filesystems on Windows take (sshfs-win, rclone, etc.).
 *
 * Status: source written and reviewed, NOT built or tested — there is
 * no Windows machine in this run. Build it on Windows with Visual
 * Studio + the WinFsp SDK (see README.md in this directory), then:
 *   ffs_winfsp.exe <image.ffs> <drive-letter>:
 *
 * Design notes:
 * - The whole volume image is held in memory (as in the FUSE driver)
 *   and written back after every mutating operation. WinFsp calls
 *   arrive on multiple threads, so every operation takes g_lock.
 * - FFS paths are absolute Unix-style ("/docs/file"); WinFsp gives
 *   backslash paths ("\\docs\\file") which are converted here.
 * - Each Open allocates a small context holding the FFS path, freed
 *   in Close; Read/Write resolve through it.
 * - FFS has no symlinks, ACLs, or alternate data streams in v1; the
 *   security descriptor is a fixed permissive one, and rename works
 *   for files only (see ffs_rename in the core).
 * - Timestamps are Unix seconds in the inode; convert to FILETIME
 *   with the 11644473600-second epoch offset.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winfsp/winfsp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "ffs_core.h"

static uint8_t *g_img = NULL;
static size_t g_len = 0;
static ffs_vol_t g_vol;
static const char *g_image_path = NULL;
static CRITICAL_SECTION g_lock;

typedef struct {
    char path[4096];
} ffs_context_t;

static void flush_image(void) {
    FILE *f;
    if (!g_image_path) return;
    ffs_sync(&g_vol);
    f = fopen(g_image_path, "wb");
    if (!f) return;
    fwrite(g_img, 1, g_len, f);
    fclose(f);
}

/* Convert a WinFsp path ("\docs\file.txt") to an FFS path ("/docs/file.txt"). */
static void to_ffs_path(const PWSTR win_path, char *out, size_t out_cap) {
    size_t i = 0;
    if (out_cap == 0) return;
    out[i++] = '/';
    if (win_path) {
        for (int j = 0; win_path[j] && i + 1 < out_cap; j++)
            out[i++] = (char)(win_path[j] == L'\\' ? '/' : win_path[j]);
    }
    if (i > 1 && out[i - 1] == '/') i--; /* strip trailing slash */
    out[i] = 0;
}

static UINT64 unix_to_filetime(uint64_t unix_seconds) {
    return (unix_seconds + 11644473600ULL) * 10000000ULL;
}

static NTSTATUS fill_info(const char *ffs_path, FSP_FSCTL_FILE_INFO *info) {
    uint64_t ino = 0;
    uint8_t inode[FFS_INODE_SIZE];
    uint32_t size = 0;
    uint64_t t;
    if (ffs_lookup(&g_vol, ffs_path, &ino) != 0 ||
        ffs_read_inode(&g_vol, ino, inode) != 0)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    size = (uint32_t)inode[4];
    memset(info, 0, sizeof *info);
    info->FileAttributes = (inode[0] == FFS_TYPE_DIR)
        ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    memcpy(&t, inode + 8, 8);
    info->CreationTime = info->LastAccessTime =
        info->LastWriteTime = info->ChangeTime = unix_to_filetime(t);
    info->AllocationSize = (size + FFS_BLOCK_SIZE - 1) / FFS_BLOCK_SIZE * FFS_BLOCK_SIZE;
    info->FileSize = size;
    info->NumberOfLinks = 1;
    info->FileId = ino;
    return STATUS_SUCCESS;
}

static NTSTATUS GetVolumeInfo(FSP_FILE_SYSTEM *fs, FSP_FSCTL_VOLUME_INFO *info) {
    (void)fs;
    EnterCriticalSection(&g_lock);
    info->TotalSize = g_vol.total_blocks * FFS_BLOCK_SIZE;
    info->FreeSize = g_vol.free_blocks * FFS_BLOCK_SIZE;
    info->VolumeLabelLength = (UINT16)(strlen(g_vol.label) * sizeof(WCHAR));
    for (size_t i = 0; i < strlen(g_vol.label) && i < 32; i++)
        info->VolumeLabel[i] = (WCHAR)g_vol.label[i];
    LeaveCriticalSection(&g_lock);
    return STATUS_SUCCESS;
}

static NTSTATUS GetSecurityByName(FSP_FILE_SYSTEM *fs, PWSTR file_name,
                                  PUINT32 file_attributes,
                                  PSECURITY_DESCRIPTOR security_descriptor,
                                  SIZE_T *security_descriptor_size) {
    char path[4096];
    FSP_FSCTL_FILE_INFO info;
    NTSTATUS r;
    (void)fs; (void)security_descriptor; (void)security_descriptor_size;
    to_ffs_path(file_name, path, sizeof path);
    EnterCriticalSection(&g_lock);
    r = fill_info(path, &info);
    LeaveCriticalSection(&g_lock);
    if (!NT_SUCCESS(r)) return r;
    if (file_attributes) *file_attributes = info.FileAttributes;
    return STATUS_SUCCESS;
}

static NTSTATUS Open(FSP_FILE_SYSTEM *fs, PWSTR file_name,
                     UINT32 create_options, UINT32 granted_access,
                     PVOID *file_context) {
    char path[4096];
    FSP_FSCTL_FILE_INFO info;
    NTSTATUS r;
    int creating = (create_options & FILE_CREATE) != 0;
    ffs_context_t *ctx;
    (void)fs; (void)granted_access;
    to_ffs_path(file_name, path, sizeof path);
    EnterCriticalSection(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    r = fill_info(path, &info);
    if (!NT_SUCCESS(r) && creating) {
        if (ffs_write_file(&g_vol, path, (const uint8_t *)"", 0) == 0) {
            flush_image();
            r = fill_info(path, &info);
        } else {
            r = STATUS_OBJECT_NAME_NOT_FOUND;
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!NT_SUCCESS(r)) return r;
    ctx = (ffs_context_t *)malloc(sizeof *ctx);
    if (!ctx) return STATUS_INSUFFICIENT_RESOURCES;
    strcpy_s(ctx->path, sizeof ctx->path, path);
    *file_context = ctx;
    return STATUS_SUCCESS;
}

static NTSTATUS Close(FSP_FILE_SYSTEM *fs, PVOID file_context) {
    (void)fs;
    free(file_context);
    return STATUS_SUCCESS;
}

static NTSTATUS Read(FSP_FILE_SYSTEM *fs, PVOID file_context, PVOID buffer,
                     UINT64 offset, UINT32 length, PUINT32 bytes_transferred) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    uint8_t *tmp = NULL;
    uint32_t file_len = 0, out_len = 0;
    int r;
    (void)fs;
    *bytes_transferred = 0;
    EnterCriticalSection(&g_lock);
    if (ffs_stat(&g_vol, ctx->path, NULL, &file_len) != 0) {
        LeaveCriticalSection(&g_lock);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (offset >= file_len) {
        LeaveCriticalSection(&g_lock);
        return STATUS_SUCCESS; /* EOF */
    }
    if (offset + length > file_len) length = file_len - (UINT32)offset;
    tmp = (uint8_t *)malloc(file_len ? file_len : 1);
    if (!tmp) { LeaveCriticalSection(&g_lock); return STATUS_INSUFFICIENT_RESOURCES; }
    r = ffs_read_file(&g_vol, ctx->path, tmp, file_len, &out_len);
    LeaveCriticalSection(&g_lock);
    if (r != 0) { free(tmp); return STATUS_INTERNAL_ERROR; }
    memcpy(buffer, tmp + offset, length);
    free(tmp);
    *bytes_transferred = length;
    return STATUS_SUCCESS;
}

static NTSTATUS Write(FSP_FILE_SYSTEM *fs, PVOID file_context, PVOID buffer,
                      UINT64 offset, UINT32 length, BOOLEAN write_to_eof,
                      PVOID *new_file_context, PUINT32 bytes_transferred) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    uint32_t cur_len = 0, new_len;
    uint8_t *full = NULL;
    int r;
    (void)fs; (void)write_to_eof; (void)new_file_context;
    *bytes_transferred = 0;
    EnterCriticalSection(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    if (ffs_stat(&g_vol, ctx->path, NULL, &cur_len) != 0) {
        LeaveCriticalSection(&g_lock);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    new_len = (UINT32)offset + length;
    if (new_len < cur_len) new_len = cur_len;
    full = (uint8_t *)calloc(1, new_len ? new_len : 1);
    if (!full) { LeaveCriticalSection(&g_lock); return STATUS_INSUFFICIENT_RESOURCES; }
    if (cur_len) {
        uint32_t got = 0;
        if (ffs_read_file(&g_vol, ctx->path, full, new_len, &got) != 0) {
            free(full);
            LeaveCriticalSection(&g_lock);
            return STATUS_INTERNAL_ERROR;
        }
    }
    memcpy(full + offset, buffer, length);
    r = ffs_write_file(&g_vol, ctx->path, full, new_len);
    free(full);
    if (r == 0) flush_image();
    LeaveCriticalSection(&g_lock);
    if (r != 0) return STATUS_INTERNAL_ERROR;
    *bytes_transferred = length;
    return STATUS_SUCCESS;
}

static NTSTATUS CreateDirectory(FSP_FILE_SYSTEM *fs, PWSTR file_name,
                                UINT32 create_options, UINT32 granted_access,
                                UINT32 file_attributes,
                                PSECURITY_DESCRIPTOR security_descriptor,
                                UINT64 allocation_size,
                                PVOID *file_context,
                                FSP_FSCTL_FILE_INFO *file_info) {
    char path[4096];
    NTSTATUS r;
    ffs_context_t *ctx;
    (void)fs; (void)create_options; (void)granted_access;
    (void)file_attributes; (void)security_descriptor; (void)allocation_size;
    to_ffs_path(file_name, path, sizeof path);
    EnterCriticalSection(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    r = ffs_mkdir(&g_vol, path) == 0 ? STATUS_SUCCESS : STATUS_OBJECT_NAME_COLLISION;
    if (NT_SUCCESS(r)) {
        flush_image();
        r = fill_info(path, file_info);
    }
    LeaveCriticalSection(&g_lock);
    if (!NT_SUCCESS(r)) return r;
    ctx = (ffs_context_t *)malloc(sizeof *ctx);
    if (!ctx) return STATUS_INSUFFICIENT_RESOURCES;
    strcpy_s(ctx->path, sizeof ctx->path, path);
    *file_context = ctx;
    return STATUS_SUCCESS;
}

static NTSTATUS Delete(FSP_FILE_SYSTEM *fs, PVOID file_context, PWSTR file_name) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    NTSTATUS r;
    (void)fs; (void)file_name;
    EnterCriticalSection(&g_lock);
    r = ffs_delete(&g_vol, ctx->path) == 0 ? STATUS_SUCCESS
                                           : STATUS_DIRECTORY_NOT_EMPTY;
    if (NT_SUCCESS(r)) flush_image();
    LeaveCriticalSection(&g_lock);
    return r;
}

static NTSTATUS Rename(FSP_FILE_SYSTEM *fs, PVOID file_context,
                       PWSTR file_name, PWSTR new_file_name,
                       BOOLEAN replace_if_exists) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    char new_path[4096];
    NTSTATUS r;
    (void)fs; (void)file_name; (void)replace_if_exists;
    to_ffs_path(new_file_name, new_path, sizeof new_path);
    EnterCriticalSection(&g_lock);
    r = ffs_rename(&g_vol, ctx->path, new_path) == 0
        ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
    if (NT_SUCCESS(r)) {
        flush_image();
        strcpy_s(ctx->path, sizeof ctx->path, new_path);
    }
    LeaveCriticalSection(&g_lock);
    return r;
}

static NTSTATUS SetBasicInfo(FSP_FILE_SYSTEM *fs, PVOID file_context,
                             UINT32 file_attributes,
                             UINT64 creation_time, UINT64 last_access_time,
                             UINT64 last_write_time, UINT64 change_time,
                             FSP_FSCTL_FILE_INFO *file_info) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    NTSTATUS r;
    (void)fs; (void)file_attributes; (void)creation_time;
    (void)last_access_time; (void)last_write_time; (void)change_time;
    EnterCriticalSection(&g_lock);
    r = fill_info(ctx->path, file_info);
    LeaveCriticalSection(&g_lock);
    return r;
}

static NTSTATUS SetFileSize(FSP_FILE_SYSTEM *fs, PVOID file_context,
                            UINT64 new_size, BOOLEAN set_allocation_size,
                            FSP_FSCTL_FILE_INFO *file_info) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    NTSTATUS r;
    (void)fs; (void)set_allocation_size;
    if (new_size > 0xFFFFFFFFULL) return STATUS_INVALID_PARAMETER;
    EnterCriticalSection(&g_lock);
    ffs_now_seconds = (uint64_t)time(NULL);
    r = ffs_truncate(&g_vol, ctx->path, (uint32_t)new_size) == 0
        ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
    if (NT_SUCCESS(r)) {
        flush_image();
        r = fill_info(ctx->path, file_info);
    }
    LeaveCriticalSection(&g_lock);
    return r;
}

static NTSTATUS ReadDirectory(FSP_FILE_SYSTEM *fs, PVOID file_context,
                              PWSTR pattern, PWSTR marker,
                              PVOID buffer, UINT32 length,
                              PUINT32 bytes_transferred) {
    ffs_context_t *ctx = (ffs_context_t *)file_context;
    char list[8192];
    char *save = NULL, *line;
    (void)fs; (void)pattern; (void)marker;
    *bytes_transferred = 0;
    EnterCriticalSection(&g_lock);
    if (ffs_list(&g_vol, ctx->path, list, sizeof list) != 0) {
        LeaveCriticalSection(&g_lock);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    LeaveCriticalSection(&g_lock);
    line = strtok_s(list, "\n", &save);
    while (line) {
        size_t n = strlen(line);
        int is_dir = n > 0 && line[n - 1] == '/';
        FSP_FSCTL_DIR_INFO *di;
        size_t name_len;
        if (is_dir) line[n - 1] = 0;
        name_len = strlen(line);
        di = (FSP_FSCTL_DIR_INFO *)((char *)buffer + *bytes_transferred);
        if (*bytes_transferred + sizeof *di + name_len * sizeof(WCHAR) > length)
            break;
        memset(di, 0, sizeof *di);
        di->Size = (UINT16)(sizeof *di + name_len * sizeof(WCHAR));
        for (size_t k = 0; k < name_len; k++)
            di->FileNameBuf[k] = (WCHAR)line[k];
        /* Attributes come from a second lookup; keep v1 simple and mark
         * directories by the trailing slash we already stripped. */
        di->FileInfo.FileAttributes = is_dir ? FILE_ATTRIBUTE_DIRECTORY
                                             : FILE_ATTRIBUTE_NORMAL;
        *bytes_transferred += di->Size;
        line = strtok_s(NULL, "\n", &save);
    }
    return STATUS_SUCCESS;
}

static const FSP_FILE_SYSTEM_INTERFACE FfsInterface = {
    .GetVolumeInfo = GetVolumeInfo,
    .GetSecurityByName = GetSecurityByName,
    .Open = Open,
    .Close = Close,
    .Read = Read,
    .Write = Write,
    .CreateDirectory = CreateDirectory,
    .Delete = Delete,
    .Rename = Rename,
    .SetBasicInfo = SetBasicInfo,
    .SetFileSize = SetFileSize,
    .ReadDirectory = ReadDirectory,
};

int wmain(int argc, WCHAR **argv) {
    FSP_FILE_SYSTEM *fs = NULL;
    NTSTATUS r;
    if (argc < 3) {
        fwprintf(stderr, L"usage: ffs_winfsp.exe <image.ffs> <drive-letter>:\n");
        return 2;
    }
    {
        char image_a[1024];
        FILE *f;
        long n;
        WideCharToMultiByte(CP_UTF8, 0, argv[1], -1, image_a, sizeof image_a, NULL, NULL);
        f = fopen(image_a, "rb");
        if (!f) { fwprintf(stderr, L"cannot read image\n"); return 1; }
        fseek(f, 0, SEEK_END);
        n = ftell(f);
        fseek(f, 0, SEEK_SET);
        g_img = (uint8_t *)malloc((size_t)n);
        if (!g_img || fread(g_img, 1, (size_t)n, f) != (size_t)n) {
            fwprintf(stderr, L"cannot load image\n");
            fclose(f);
            return 1;
        }
        fclose(f);
        g_len = (size_t)n;
        g_image_path = _strdup(image_a);
        if (ffs_mount(&g_vol, g_img, g_len) != 0) {
            fwprintf(stderr, L"not a valid FFS volume\n");
            return 1;
        }
    }
    InitializeCriticalSection(&g_lock);
    r = FspFileSystemCreate(L"" FSP_FSCTL_VOLUME_PREFIX L"\\FFS",
                            &FfsInterface, NULL, &fs);
    if (!NT_SUCCESS(r)) {
        fwprintf(stderr, L"FspFileSystemCreate failed: 0x%08x\n", r);
        return 1;
    }
    FspFileSystemSetMountPoint(fs, argv[2]);
    r = FspFileSystemStartDispatcher(fs, 0);
    if (!NT_SUCCESS(r)) {
        fwprintf(stderr, L"dispatcher failed: 0x%08x\n", r);
        return 1;
    }
    FspFileSystemStopDispatcher(fs);
    FspFileSystemDelete(fs);
    flush_image();
    return 0;
}
