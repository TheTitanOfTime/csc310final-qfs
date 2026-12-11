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
static inline int qfst_check_chain(const qfst_superblock *sb,
                                  const uint16_t *fat, uint16_t start,
                                  uint32_t size)
{
    uint32_t n = qfst_blocks_needed(sb, size);

    if (n == 0) {
        if (start != QFST_END_OF_CHAIN) {
            fprintf(stderr, "Error: empty file has starting block %u, "
                    "not 0xFFFF\n", start);
            return -1;
        }
        return 0;
    }

    uint32_t b = start;
    for (uint32_t i = 0; i < n; i++) {
        if (i >= sb->total_blocks) {
            fprintf(stderr, "Error: the block chain loops\n");
            return -1;
        }
        if (b == 0 || b >= sb->total_blocks) {
            fprintf(stderr, "Error: the chain reaches invalid block "
                    "%u\n", b);
            return -1;
        }
        if (fat[b] == QFST_FAT_FREE) {
            fprintf(stderr, "Error: the chain reaches free block %u\n", b);
            return -1;
        }
        uint16_t next = fat[b];
        if (i + 1 < n) {
            if (next == QFST_END_OF_CHAIN) {
                fprintf(stderr, "Error: the chain ends after %u of the "
                        "%u blocks its size needs\n", i + 1, n);
                return -1;
            }
            b = next;
        } else if (next != QFST_END_OF_CHAIN) {
            fprintf(stderr, "Error: the chain continues past the %u "
                    "block(s) its size needs\n", n);
            return -1;
        }
    }
    return 0;
}

#endif /* QFST_H */