/* ffs.c - Fisix File System (FFS) support for GRUB.  */
/*
 *  GRUB  --  GRand Unified Bootloader
 *  Copyright (C) 2026  Asher Lagarde and contributors
 *
 *  GRUB is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This file is an original implementation of the FFS on-disk format
 *  (see FisixOS docs/FFS.md) written for GRUB. It is read-only: GRUB
 *  only ever needs to read kernels and configs off a boot volume.
 *  It follows the pattern of grub-core/fs/minix.c. The FFS format
 *  itself is GPLv2 in FisixOS; this GRUB module file is GPLv3+ so it
 *  can link into GRUB, like every other file in grub-core/fs/.
 */

#include <grub/err.h>
#include <grub/file.h>
#include <grub/mm.h>
#include <grub/misc.h>
#include <grub/disk.h>
#include <grub/dl.h>
#include <grub/types.h>
#include <grub/i18n.h>
#include <grub/lockdown.h>

GRUB_MOD_LICENSE ("GPLv3+");

/* On-disk format, see FisixOS docs/FFS.md. All integers little-endian. */
#define FFS_BLOCK_SIZE 4096
#define FFS_MAGIC "FISIXFS1"
#define FFS_VERSION 1
#define FFS_INODE_SIZE 128
#define FFS_DIRENT_SIZE 64
#define FFS_MAX_NAME 48
#define FFS_DIRECT_COUNT 8
#define FFS_PTRS_PER_BLOCK (FFS_BLOCK_SIZE / 8)
#define FFS_TYPE_FILE 1
#define FFS_TYPE_DIR 2
#define FFS_ROOT_INODE 1

struct grub_ffs_sblock
{
  grub_uint8_t magic[8];
  grub_uint32_t version;
  grub_uint32_t block_size;
  grub_uint64_t total_blocks;
  grub_uint64_t inode_count;
  grub_uint64_t inode_table_start;
  grub_uint64_t inode_table_blocks;
  grub_uint64_t bitmap_start;
  grub_uint64_t bitmap_blocks;
  grub_uint64_t data_start;
  grub_uint64_t root_inode;
  grub_uint64_t free_blocks;
  grub_uint8_t label[32];
  grub_uint8_t uuid[16];
  grub_uint32_t flags;
  grub_uint32_t generation;
  grub_uint32_t crc32;
} GRUB_PACKED;

struct grub_ffs_inode
{
  grub_uint8_t type;
  grub_uint8_t flags;
  grub_uint16_t reserved;
  grub_uint32_t size;
  grub_uint64_t mtime;
  grub_uint64_t atime;
  grub_uint64_t ctime;
  grub_uint32_t link_count;
  grub_uint32_t mode;
  grub_uint64_t direct[FFS_DIRECT_COUNT];
  grub_uint64_t indirect;
  grub_uint64_t double_indirect;
  grub_uint64_t reserved2;
} GRUB_PACKED;

struct grub_ffs_data
{
  grub_disk_t disk;
  struct grub_ffs_sblock sblock;
  struct grub_ffs_inode inode;
  grub_uint64_t ino;
  grub_uint64_t file_size;
};

static grub_disk_addr_t
grub_ffs_block2sect (grub_uint64_t block)
{
  return (grub_disk_addr_t) block * (FFS_BLOCK_SIZE / GRUB_DISK_SECTOR_SIZE);
}

static grub_err_t
grub_ffs_read_inode (struct grub_ffs_data *data, grub_uint64_t ino)
{
  grub_disk_addr_t sector;
  grub_off_t offset;

  data->ino = ino;
  sector = grub_ffs_block2sect (data->sblock.inode_table_start);
  offset = ino * FFS_INODE_SIZE;
  sector += offset / GRUB_DISK_SECTOR_SIZE;
  offset %= GRUB_DISK_SECTOR_SIZE;
  return grub_disk_read (data->disk, sector, offset,
			 sizeof (struct grub_ffs_inode), &data->inode);
}

/* Map logical block N of the current inode to a physical block number.
   Returns 0 when the logical block is unmapped (reads as zeroes). */
static grub_uint64_t
grub_ffs_map_block (struct grub_ffs_data *data, grub_uint64_t logical)
{
  grub_uint64_t phys = 0;

  if (logical < FFS_DIRECT_COUNT)
    return data->inode.direct[logical];

  if (logical < FFS_DIRECT_COUNT + FFS_PTRS_PER_BLOCK)
    {
      grub_uint64_t ind = data->inode.indirect;
      grub_uint64_t idx = logical - FFS_DIRECT_COUNT;
      if (!ind)
	return 0;
      grub_disk_read (data->disk, grub_ffs_block2sect (ind),
		      idx * sizeof (grub_uint64_t),
		      sizeof (grub_uint64_t), &phys);
      return phys;
    }

  {
    grub_uint64_t dbl = data->inode.double_indirect;
    grub_uint64_t rem = logical - FFS_DIRECT_COUNT - FFS_PTRS_PER_BLOCK;
    grub_uint64_t outer = rem / FFS_PTRS_PER_BLOCK;
    grub_uint64_t inner = rem % FFS_PTRS_PER_BLOCK;
    grub_uint64_t ind = 0;
    if (!dbl || rem >= (grub_uint64_t) FFS_PTRS_PER_BLOCK * FFS_PTRS_PER_BLOCK)
      return 0;
    grub_disk_read (data->disk, grub_ffs_block2sect (dbl),
		    outer * sizeof (grub_uint64_t),
		    sizeof (grub_uint64_t), &ind);
    if (!ind)
      return 0;
    grub_disk_read (data->disk, grub_ffs_block2sect (ind),
		    inner * sizeof (grub_uint64_t),
		    sizeof (grub_uint64_t), &phys);
    return phys;
  }
}

/* Read LEN bytes at file offset POS of the current inode into BUF.
   Unmapped blocks read as zeroes. */
static grub_err_t
grub_ffs_read_file (struct grub_ffs_data *data, grub_off_t pos,
		    grub_size_t len, char *buf)
{
  while (len > 0)
    {
      grub_uint64_t logical = pos / FFS_BLOCK_SIZE;
      grub_off_t in_block = pos % FFS_BLOCK_SIZE;
      grub_size_t chunk = FFS_BLOCK_SIZE - (grub_size_t) in_block;
      grub_uint64_t phys;
      if (chunk > len)
	chunk = len;
      phys = grub_ffs_map_block (data, logical);
      if (!phys)
	grub_memset (buf, 0, chunk);
      else
	{
	  grub_err_t err = grub_disk_read (data->disk,
					   grub_ffs_block2sect (phys),
					   in_block, chunk, buf);
	  if (err)
	    return err;
	}
      buf += chunk;
      pos += chunk;
      len -= chunk;
    }
  return GRUB_ERR_NONE;
}

static grub_err_t
grub_ffs_find_file (struct grub_ffs_data *data, const char *path)
{
  const char *p = path;
  grub_uint64_t ino = FFS_ROOT_INODE;
  grub_err_t err;

  while (1)
    {
      const char *slash;
      grub_size_t len;
      grub_uint64_t dir_size, nentries, i;
      int found = 0;

      while (*p == '/')
	p++;
      if (*p == 0)
	{
	  /* Path resolved to a directory (or the root itself). */
	  return grub_ffs_read_inode (data, ino);
	}
      slash = grub_strchr (p, '/');
      len = slash ? (grub_size_t) (slash - p) : grub_strlen (p);
      if (len == 0 || len > FFS_MAX_NAME)
	return grub_error (GRUB_ERR_BAD_FILENAME, N_("invalid file name"));

      err = grub_ffs_read_inode (data, ino);
      if (err)
	return err;
      if (data->inode.type != FFS_TYPE_DIR)
	return grub_error (GRUB_ERR_BAD_FILE_TYPE, N_("not a directory"));
      dir_size = data->inode.size;
      nentries = dir_size / FFS_DIRENT_SIZE;
      for (i = 0; i < nentries; i++)
	{
	  grub_uint8_t entry[FFS_DIRENT_SIZE];
	  grub_uint64_t logical = (i * FFS_DIRENT_SIZE) / FFS_BLOCK_SIZE;
	  grub_off_t off = (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE;
	  grub_uint64_t phys = grub_ffs_map_block (data, logical);
	  grub_uint64_t child;
	  if (!phys)
	    continue;
	  err = grub_disk_read (data->disk, grub_ffs_block2sect (phys),
				off, FFS_DIRENT_SIZE, entry);
	  if (err)
	    return err;
	  child = ((grub_uint64_t) entry[0]) | ((grub_uint64_t) entry[1] << 8)
	    | ((grub_uint64_t) entry[2] << 16) | ((grub_uint64_t) entry[3] << 24)
	    | ((grub_uint64_t) entry[4] << 32) | ((grub_uint64_t) entry[5] << 40)
	    | ((grub_uint64_t) entry[6] << 48) | ((grub_uint64_t) entry[7] << 56);
	  if (child == 0)
	    continue;
	  if (entry[9] == len && grub_memcmp (entry + 16, p, len) == 0)
	    {
	      ino = child;
	      found = 1;
	      break;
	    }
	}
      if (!found)
	return grub_error (GRUB_ERR_FILE_NOT_FOUND, N_("file not found"));
      if (!slash)
	return grub_ffs_read_inode (data, ino);
      p = slash + 1;
    }
}

static struct grub_ffs_data *
grub_ffs_mount (grub_disk_t disk)
{
  struct grub_ffs_data *data;
  grub_err_t err;

  data = grub_malloc (sizeof (*data));
  if (!data)
    return 0;
  data->disk = disk;
  err = grub_disk_read (disk, 0, 0,
			sizeof (struct grub_ffs_sblock), &data->sblock);
  if (err)
    goto fail;
  /* Superblock sanity checks (magic, version, geometry). The CRC32 is
     deliberately not verified here: no other GRUB fs module verifies
     checksums at mount, and a corrupt superblock fails these checks
     in practice. */
  if (grub_memcmp (data->sblock.magic, FFS_MAGIC, 8) != 0
      || data->sblock.version != FFS_VERSION
      || data->sblock.block_size != FFS_BLOCK_SIZE
      || data->sblock.total_blocks == 0
      || data->sblock.data_start >= data->sblock.total_blocks
      || data->sblock.inode_table_start + data->sblock.inode_table_blocks
	   > data->sblock.data_start
      || data->sblock.root_inode != FFS_ROOT_INODE)
    {
      grub_error (GRUB_ERR_BAD_FS, N_("not an FFS filesystem"));
      goto fail;
    }
  return data;

 fail:
  grub_free (data);
  return 0;
}

static grub_err_t
grub_ffs_dir (grub_device_t device, const char *path,
	      grub_fs_dir_hook_t hook, void *hook_data)
{
  struct grub_ffs_data *data = grub_ffs_mount (device->disk);
  grub_uint64_t dir_size, nentries, i;
  grub_err_t err;
  struct grub_dirhook_info info;

  if (!data)
    return grub_errno;
  grub_memset (&info, 0, sizeof (info));
  err = grub_ffs_find_file (data, path);
  if (err)
    goto fail;
  if (data->inode.type != FFS_TYPE_DIR)
    {
      err = grub_error (GRUB_ERR_BAD_FILE_TYPE, N_("not a directory"));
      goto fail;
    }
  dir_size = data->inode.size;
  nentries = dir_size / FFS_DIRENT_SIZE;
  for (i = 0; i < nentries; i++)
    {
      grub_uint8_t entry[FFS_DIRENT_SIZE];
      grub_uint64_t logical = (i * FFS_DIRENT_SIZE) / FFS_BLOCK_SIZE;
      grub_off_t off = (i * FFS_DIRENT_SIZE) % FFS_BLOCK_SIZE;
      grub_uint64_t phys = grub_ffs_map_block (data, logical);
      grub_uint64_t child;
      char name[FFS_MAX_NAME + 1];
      if (!phys)
	continue;
      err = grub_disk_read (data->disk, grub_ffs_block2sect (phys),
			    off, FFS_DIRENT_SIZE, entry);
      if (err)
	goto fail;
      child = ((grub_uint64_t) entry[0]) | ((grub_uint64_t) entry[1] << 8)
	| ((grub_uint64_t) entry[2] << 16) | ((grub_uint64_t) entry[3] << 24)
	| ((grub_uint64_t) entry[4] << 32) | ((grub_uint64_t) entry[5] << 40)
	| ((grub_uint64_t) entry[6] << 48) | ((grub_uint64_t) entry[7] << 56);
      if (child == 0 || entry[9] == 0 || entry[9] > FFS_MAX_NAME)
	continue;
      grub_memcpy (name, entry + 16, entry[9]);
      name[entry[9]] = 0;
      grub_memset (&info, 0, sizeof (info));
      info.dir = (entry[8] == FFS_TYPE_DIR);
      info.inode = child;
      info.inodeset = 1;
      if (hook (name, &info, hook_data))
	break;
    }
  grub_free (data);
  return GRUB_ERR_NONE;

 fail:
  grub_free (data);
  return err;
}

static grub_err_t
grub_ffs_open (struct grub_file *file, const char *name)
{
  struct grub_ffs_data *data = grub_ffs_mount (file->device->disk);
  grub_err_t err;
  if (!data)
    return grub_errno;
  err = grub_ffs_find_file (data, name);
  if (err)
    {
      grub_free (data);
      return err;
    }
  if (data->inode.type != FFS_TYPE_FILE)
    {
      grub_free (data);
      return grub_error (GRUB_ERR_BAD_FILE_TYPE, N_("not a file"));
    }
  file->size = data->inode.size;
  file->data = data;
  file->offset = 0;
  return GRUB_ERR_NONE;
}

static grub_ssize_t
grub_ffs_read (struct grub_file *file, char *buf, grub_size_t len)
{
  struct grub_ffs_data *data = file->data;
  grub_err_t err;

  if (file->offset >= file->size)
    return 0;
  if (file->offset + len > file->size)
    len = (grub_size_t) (file->size - file->offset);
  err = grub_ffs_read_file (data, file->offset, len, buf);
  if (err)
    return -1;
  file->offset += len;
  return (grub_ssize_t) len;
}

static grub_err_t
grub_ffs_close (struct grub_file *file)
{
  grub_free (file->data);
  return GRUB_ERR_NONE;
}

static grub_err_t
grub_ffs_label (grub_device_t device, char **label)
{
  struct grub_ffs_data *data = grub_ffs_mount (device->disk);
  if (!data)
    return grub_errno;
  *label = grub_strndup ((const char *) data->sblock.label, 32);
  grub_free (data);
  if (!*label)
    return grub_errno;
  return GRUB_ERR_NONE;
}

static grub_err_t
grub_ffs_uuid (grub_device_t device, char **uuid)
{
  struct grub_ffs_data *data = grub_ffs_mount (device->disk);
  const grub_uint8_t *u;
  if (!data)
    return grub_errno;
  u = data->sblock.uuid;
  *uuid = grub_xasprintf ("%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
			  "%02x%02x%02x%02x%02x%02x",
			  u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
			  u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
  grub_free (data);
  if (!*uuid)
    return grub_errno;
  return GRUB_ERR_NONE;
}

static grub_err_t
grub_ffs_mtime (grub_device_t device, grub_int64_t *timebuf)
{
  struct grub_ffs_data *data = grub_ffs_mount (device->disk);
  grub_err_t err;
  if (!data)
    return grub_errno;
  err = grub_ffs_read_inode (data, FFS_ROOT_INODE);
  if (err)
    {
      grub_free (data);
      return err;
    }
  *timebuf = (grub_int64_t) data->inode.mtime;
  grub_free (data);
  return GRUB_ERR_NONE;
}

static struct grub_fs grub_ffs_fs =
{
  .name = "ffs",
  .fs_dir = grub_ffs_dir,
  .fs_open = grub_ffs_open,
  .fs_read = grub_ffs_read,
  .fs_close = grub_ffs_close,
  .fs_label = grub_ffs_label,
  .fs_uuid = grub_ffs_uuid,
  .fs_mtime = grub_ffs_mtime,
};

GRUB_MOD_INIT (ffs)
{
  grub_fs_register (&grub_ffs_fs);
}

GRUB_MOD_FINI (ffs)
{
  grub_fs_unregister (&grub_ffs_fs);
}
