/* 
** qfs.h -- Data structures and helper functions for QFS-T (version 2)
**
** Group members: zachary          Date: 12/10/26
**
** Shared by every program. Changes from the version 1 header:
**   - the superblock has fat_blocks in the first two reserved bytes;
**   - there are FAT constants, a deleted-entry marker, and FAT helpers;
**   - data blocks have no flag byte and no next-block field, so the
**     flag/next helpers are gone and block b starts at D + b*B, where
**     D = 8192 + F*B.
*/

#ifndef QFST_H
#define QFST_H

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Constants ---------------- */

#define QFST_MAGIC          0x51
#define QFST_VERSION        2

#define QFST_DIR_OFFSET     32
#define QFST_NUM_ENTRIES    255
#define QFST_FAT_OFFSET     8192      /* the FAT starts here              */

#define QFST_MAX_IMAGE      125829120L /* 120 MiB                         */

#define QFST_FAT_FREE       0x0000    /* FAT value: block is free         */
#define QFST_FAT_RESERVED   0xFFFE    /* FAT entry 0 only                 */
#define QFST_END_OF_CHAIN   0xFFFF    /* last block / empty file's start  */

#define QFST_DELETED        0xE5      /* first byte of a deleted entry    */

#define QFST_MAX_NAME       22
#define QFST_MAX_LABEL      14
#define QFST_DEFAULT_PERMS  0x17

/* ---------------- On-disk structures ---------------- */

#pragma pack(push, 1)

typedef struct {
    uint8_t  fs_type;              /* 0x51                                */
    uint16_t total_blocks;         /* N: blocks, including reserved 0     */
    uint16_t available_blocks;     /* free blocks                         */
    uint16_t bytes_per_block;      /* B: 512, 1024, or 2048               */
    uint8_t  total_direntries;     /* 255                                 */
    uint8_t  available_direntries; /* free directory entries              */
    uint8_t  version;              /* 2                                   */
    uint16_t fat_blocks;           /* F: size of the FAT in blocks        */
    uint8_t  reserved[5];          /* all 0                               */
    char     label[15];
} qfst_superblock;

typedef struct {
    char     filename[23];
    uint8_t  permissions;
    uint8_t  owner_id;
    uint8_t  group_id;
    uint16_t starting_block;
    uint32_t file_size;
} qfst_direntry;

#pragma pack(pop)

_Static_assert(sizeof(qfst_superblock) == 32, "superblock must be 32 bytes");
_Static_assert(sizeof(qfst_direntry) == 32, "directory entry must be 32 bytes");

/* ---------------- Layout helpers ---------------- */

/* D: byte offset of block 0, which follows the FAT. */
static inline long qfst_data_offset(const qfst_superblock *sb)
{
    return QFST_FAT_OFFSET + (long)sb->fat_blocks * sb->bytes_per_block;
}

/* Byte offset where block b starts: D + b*B. */
static inline long qfst_block_offset(const qfst_superblock *sb, uint16_t b)
{
    return qfst_data_offset(sb) + (long)b * sb->bytes_per_block;
}

static inline long qfst_entry_offset(int i)
{
    return QFST_DIR_OFFSET + (long)i * sizeof(qfst_direntry);
}

/* Blocks a file of `size` bytes needs: size / B rounded up (0 if empty). */
static inline uint32_t qfst_blocks_needed(const qfst_superblock *sb,
                                         uint32_t size)
{
    uint32_t B = sb->bytes_per_block;
    return (uint32_t)(((uint64_t)size + B - 1) / B);
}

/* ---------------- Superblock, directory ---------------- */

/*
** Read the superblock and check that this is a QFS-T image: magic number,
** version exactly 2 (so version 1 images are refused), and sizes that are
** consistent enough that the FAT can be read safely.
*/
static inline int qfst_read_superblock(FILE *fp, qfst_superblock *sb)
{
    if (fseek(fp, 0, SEEK_SET) != 0 ||
        fread(sb, sizeof(*sb), 1, fp) != 1) {
        fprintf(stderr, "Error: can't read the superblock\n");
        return -1;
    }
    if (sb->fs_type != QFST_MAGIC) {
        fprintf(stderr, "Error: not a QFS image (fs_type is 0x%02X)\n",
                sb->fs_type);
        return -1;
    }
    if (sb->version != QFST_VERSION) {
        fprintf(stderr, "Error: QFS version %u is not supported "
                "(need version 2)\n", sb->version);
        return -1;
    }
    if ((sb->bytes_per_block != 512 && sb->bytes_per_block != 1024 &&
         sb->bytes_per_block != 2048) || sb->total_blocks < 2 ||
        (uint32_t)sb->fat_blocks * sb->bytes_per_block <
            2u * sb->total_blocks) {
        fprintf(stderr, "Error: the superblock is inconsistent\n");
        return -1;
    }
    return 0;
}

static inline int qfst_write_superblock(FILE *fp, const qfst_superblock *sb)
{
    if (fseek(fp, 0, SEEK_SET) != 0 ||
        fwrite(sb, sizeof(*sb), 1, fp) != 1) {
        fprintf(stderr, "Error: can't write the superblock\n");
        return -1;
    }
    return 0;
}

static inline int qfst_read_entry(FILE *fp, int i, qfst_direntry *e)
{
    if (fseek(fp, qfst_entry_offset(i), SEEK_SET) != 0 ||
        fread(e, sizeof(*e), 1, fp) != 1) {
        fprintf(stderr, "Error: can't read directory entry %d\n", i);
        return -1;
    }
    return 0;
}

static inline int qfst_write_entry(FILE *fp, int i, const qfst_direntry *e)
{
    if (fseek(fp, qfst_entry_offset(i), SEEK_SET) != 0 ||
        fwrite(e, sizeof(*e), 1, fp) != 1) {
        fprintf(stderr, "Error: can't write directory entry %d\n", i);
        return -1;
    }
    return 0;
}

/*
** Find an IN-USE file by name (case-sensitive). Never-used entries (first
** byte 0) and deleted entries (first byte 0xE5) can't match. Returns the
** index and fills *e, or returns -1.
*/
static inline int qfst_find_file(FILE *fp, const char *name, qfst_direntry *e)
{
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        if (qfst_read_entry(fp, i, e) != 0)
            return -1;
        if (e->filename[0] != '\0' &&
            (uint8_t)e->filename[0] != QFST_DELETED &&
            strncmp(e->filename, name, sizeof(e->filename)) == 0)
            return i;
    }
    return -1;
}

/* ---------------- FAT ---------------- */

/*
** Read the FAT (one uint16_t per block, N entries) into a malloc'd array.
** The caller frees it. Returns NULL (after a message) on failure.
*/
static inline uint16_t *qfst_read_fat(FILE *fp, const qfst_superblock *sb)
{
    uint16_t *fat = malloc((size_t)sb->total_blocks * sizeof(uint16_t));
    if (fat == NULL) {
        perror("malloc");
        return NULL;
    }
    if (fseek(fp, QFST_FAT_OFFSET, SEEK_SET) != 0 ||
        fread(fat, sizeof(uint16_t), sb->total_blocks, fp) !=
            sb->total_blocks) {
        fprintf(stderr, "Error: can't read the FAT\n");
        free(fat);
        return NULL;
    }
    return fat;   /* little-endian on disk = little-endian VM */
}

/*
** Check, without reading any data, that the chain starting at `start`
** is exactly right for a file of `size` bytes: every block is a real
** block other than 0, none is free, the chain has exactly the number of
** blocks the size needs, and it ends with 0xFFFF there. An empty file
** must have start 0xFFFF. Prints a message and returns -1 on damage.
*/
int qfst_chain(qfst *fs, const qfst_direntry *e, uint16_t **blocks,
               uint32_t *n)
{
    (void)fs;
    (void)e;
    (void)blocks;
    (void)n;
    return -ENOSYS;
}

/*
** TODO: qfst_read_data (used by read_file, and by a FUSE read).
** Copy up to `size` bytes of the file, starting `offset` bytes in, into
** buf; return how many were copied (0 at or past the end of the file).
** Byte pos of the file is byte pos % B of block chain[pos / B]. Never
** copy past file_size.
*/
long qfst_read_data(qfst *fs, const qfst_direntry *e, uint32_t offset,
                    uint32_t size, uint8_t *buf)
{
    (void)fs;
    (void)e;
    (void)offset;
    (void)size;
    (void)buf;
    return -ENOSYS;
}

/*
** TODO: qfst_add (spec "Operations: Add a file"; used by write_file).
** 1. Check everything first, changing nothing: the name is valid
**    (-EINVAL), not already in use (-EEXIST); there is a never-used
**    entry, or else a deleted one (-ENOSPC); and there are n free
**    blocks, lowest-numbered first, starting at block 1 (-ENOSPC).
** 2. Write in this order, so a crash can only leave lost blocks:
**    the data into the blocks (only the file's bytes in the last one),
**    then the chain in fs->fat with 0xFFFF at the end, update
**    available_blocks, set fs->dirty and qfst_sync(fs);
**    then the directory entry (permissions as given, owner and group 0,
**    starting block 0xFFFF for an empty file), then available_direntries.
** 3. Return the entry's index.
*/
int qfst_add(qfst *fs, const char *name, const uint8_t *data,
             uint32_t size, uint8_t permissions)
{
    (void)fs;
    (void)name;
    (void)data;
    (void)size;
    (void)permissions;
    return -ENOSYS;
}

/*
** TODO: qfst_delete (spec "Operations: Delete a file"; used by
** delete_file).
** Find the in-use file (-ENOENT if none) and get its chain (return the
** error if it's damaged, changing nothing). Write 0xE5 over the FIRST
** BYTE ONLY of its entry and write the entry FIRST; then set each block's
** FAT entry to 0x0000, add n to available_blocks and 1 to
** available_direntries, and set fs->dirty. Data blocks are not touched.
*/
int qfst_delete(qfst *fs, const char *name)
{
    (void)fs;
    (void)name;
    return -ENOSYS;
}

/*
** TODO: qfst_undelete (spec "Undelete"; used by undelete_file).
** 1. -EINVAL if the name isn't valid; -EEXIST if it's in use.
** 2. In table order, look at deleted entries (first byte 0xE5) whose
**    name is the same length as `name` and matches it after the first
**    character.
** 3. One can be undeleted if its file is empty, or if blocks s .. s+n-1
**    (s = starting block, n = ceil(size / B)) are all >= 1, below
**    total_blocks, and free in the FAT.
** 4. For the first that can: link s -> s+1 -> ... -> 0xFFFF in the FAT,
**    update available_blocks, set fs->dirty and qfst_sync(fs); then
**    restore the first character and write the entry; then update
**    available_direntries. Return the entry's index.
** 5. Otherwise return -EBUSY if some entry matched, else -ENOENT.
*/
int qfst_undelete(qfst *fs, const char *name)
{
    (void)fs;
    (void)name;
    return -ENOSYS;
}

#endif /* QFST_H */