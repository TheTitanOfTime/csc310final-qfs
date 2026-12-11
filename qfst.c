/*
** qfst.c -- The QFS-T core library
**
** CSC310 Operating Systems -- QFS-T final project
** Group members: Aurelien Buisine, Kate Francis, Zachary Nedell
** Date: 12/10/26
**
** Part 1 is the course starter code. Part 2 was written by:
**   qfst_chain, qfst_delete, qfst_undelete   Kate Francis
**   qfst_add                                 Aurelien Buisine
**   qfst_read_data                           Aurelien Buisine (with
**                                            read_file, Zach's program)
**
** See qfst.h for what each function does. The comments here explain how.
**
** PART 1 (provided, complete): geometry, names, opening and closing an
** image, loading and writing back the FAT, reading and writing directory
** entries and blocks, and finding a file by name.
**
** PART 2 (yours): the five functions at the end of this file, marked
** TODO. Each comment says what the function must do and which spec
** section defines it.
** Section names in comments ("spec, Undelete") refer to the QFS-T
** specification.
*/

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "qfst.h"

/* ------------------------------------------------------------------ */
/* Geometry and small helpers                                          */
/* ------------------------------------------------------------------ */

int qfst_geometry(long size, uint16_t *B, uint16_t *F, uint16_t *N)
{
    uint16_t bs;
    if (size <= 31457280L)           /* up to 30 MiB  */
        bs = 512;
    else if (size <= 62914560L)      /* up to 60 MiB  */
        bs = 1024;
    else if (size <= QFST_MAX_IMAGE) /* up to 120 MiB */
        bs = 2048;
    else
        return -EFBIG;

    if (size < QFST_FAT_OFFSET)
        return -EINVAL;

    /*
    ** A = whole blocks after the first 8,192 bytes.
    ** F = ceil(2A / (B + 2)): each data block costs B bytes plus a
    **     2-byte FAT entry, so the FAT's share of the space is 2/(B+2).
    **     (x + d - 1) / d is integer division rounded up.
    ** N = A - F data blocks.
    */
    long A = (size - QFST_FAT_OFFSET) / bs;
    long fat = (2 * A + (bs + 2) - 1) / (bs + 2);
    long n = A - fat;
    if (n < 2)                       /* block 0 plus at least one more */
        return -EINVAL;

    *B = bs;
    *F = (uint16_t)fat;
    *N = (uint16_t)n;
    return 0;
}

uint32_t qfst_blocks_needed(const qfst *fs, uint32_t size)
{
    uint32_t B = fs->sb.bytes_per_block;
    return (size + B - 1) / B;
}

long qfst_block_offset(const qfst *fs, uint16_t b)
{
    return fs->data_offset + (long)b * fs->sb.bytes_per_block;
}

int qfst_name_valid(const char *name)
{
    size_t len = strlen(name);
    if (len < 1 || len > QFST_MAX_NAME)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x21 || c > 0x7E || c == '/')
            return 0;
    }
    return 1;
}

void qfst_entry_name(const qfst_direntry *e, char *out)
{
    memcpy(out, e->filename, sizeof(e->filename));
    out[sizeof(e->filename)] = '\0';    /* in case the entry has no NUL */
    if ((unsigned char)out[0] == QFST_ENTRY_DELETED)
        out[0] = '?';
}

int qfst_entry_in_use(const qfst_direntry *e)
{
    unsigned char first = (unsigned char)e->filename[0];
    return first != QFST_ENTRY_UNUSED && first != QFST_ENTRY_DELETED;
}

const char *qfst_strerror(int rc)
{
    switch (rc) {
    case -EMEDIUMTYPE:
        return "not a QFS image";
    case -EPROTONOSUPPORT:
        return "not a QFS-T (version 2) image";
    case -EUCLEAN:
        return "the image is damaged (run check_qfs)";
    case -ENOSYS:
        return "not implemented yet (a TODO in qfst.c)";
    default:
        return strerror(-rc);
    }
}

/* ------------------------------------------------------------------ */
/* Opening and closing                                                 */
/* ------------------------------------------------------------------ */

int qfst_open(qfst *fs, const char *path, int writable)
{
    memset(fs, 0, sizeof(*fs));
    fs->writable = writable;
    fs->fp = fopen(path, writable ? "rb+" : "rb");
    if (fs->fp == NULL)
        return -errno;

    /* Find the image size, then read the superblock. */
    if (fseek(fs->fp, 0, SEEK_END) != 0)
        goto io_error;
    long size = ftell(fs->fp);
    if (fseek(fs->fp, 0, SEEK_SET) != 0 ||
        fread(&fs->sb, sizeof(fs->sb), 1, fs->fp) != 1) {
        fclose(fs->fp);
        fs->fp = NULL;
        return -EMEDIUMTYPE;        /* too short to be a QFS image */
    }

    if (fs->sb.fs_type != QFST_MAGIC) {
        fclose(fs->fp);
        fs->fp = NULL;
        return -EMEDIUMTYPE;
    }
    if (fs->sb.version != QFST_VERSION) {
        fclose(fs->fp);
        fs->fp = NULL;
        return -EPROTONOSUPPORT;
    }

    /*
    ** Check just enough that the arrays and offsets below are safe: a
    ** legal block size, a FAT that fits in the file and has an entry for
    ** every block, and a data region that fits in the file. A damaged
    ** image that fails these can't be used at all; check_qfs reports
    ** the details.
    */
    uint32_t B = fs->sb.bytes_per_block;
    uint32_t F = fs->sb.fat_blocks;
    uint32_t N = fs->sb.total_blocks;
    if ((B != 512 && B != 1024 && B != 2048) || F == 0 || N < 2)
        goto damaged;
    fs->fat_entries = F * B / 2;
    fs->data_offset = QFST_FAT_OFFSET + (long)F * B;
    if (N > fs->fat_entries || fs->data_offset + (long)N * B > size)
        goto damaged;

    /*
    ** Load the whole FAT. Entries are little-endian on disk, and the
    ** course VMs are little-endian, so fread() gives the right values.
    */
    fs->fat = malloc((size_t)F * B);
    if (fs->fat == NULL) {
        fclose(fs->fp);
        fs->fp = NULL;
        return -ENOMEM;
    }
    if (fseek(fs->fp, QFST_FAT_OFFSET, SEEK_SET) != 0 ||
        fread(fs->fat, B, F, fs->fp) != F)
        goto io_error;
    return 0;

damaged:
    fclose(fs->fp);
    fs->fp = NULL;
    return -EUCLEAN;
io_error:
    free(fs->fat);
    fs->fat = NULL;
    fclose(fs->fp);
    fs->fp = NULL;
    return -EIO;
}

int qfst_sync(qfst *fs)
{
    if (!fs->dirty || !fs->writable)
        return 0;
    uint32_t B = fs->sb.bytes_per_block;
    uint32_t F = fs->sb.fat_blocks;
    /*
    ** FAT first, then the superblock, then fflush() so the bytes reach
    ** the image file (the kernel) rather than sitting in stdio's buffer.
    */
    if (fseek(fs->fp, QFST_FAT_OFFSET, SEEK_SET) != 0 ||
        fwrite(fs->fat, B, F, fs->fp) != F ||
        fseek(fs->fp, 0, SEEK_SET) != 0 ||
        fwrite(&fs->sb, sizeof(fs->sb), 1, fs->fp) != 1 ||
        fflush(fs->fp) != 0)
        return -EIO;
    fs->dirty = 0;
    return 0;
}

int qfst_close(qfst *fs)
{
    if (fs->fp == NULL)
        return 0;
    int rc = qfst_sync(fs);
    if (fclose(fs->fp) != 0 && rc == 0)
        rc = -EIO;
    free(fs->fat);
    fs->fat = NULL;
    fs->fp = NULL;
    return rc;
}

/* ------------------------------------------------------------------ */
/* Directory entries and blocks                                        */
/* ------------------------------------------------------------------ */

int qfst_read_entry(qfst *fs, int i, qfst_direntry *e)
{
    long off = QFST_DIR_OFFSET + (long)i * sizeof(*e);
    if (fseek(fs->fp, off, SEEK_SET) != 0 ||
        fread(e, sizeof(*e), 1, fs->fp) != 1)
        return -EIO;
    return 0;
}

int qfst_write_entry(qfst *fs, int i, const qfst_direntry *e)
{
    long off = QFST_DIR_OFFSET + (long)i * sizeof(*e);
    if (fseek(fs->fp, off, SEEK_SET) != 0 ||
        fwrite(e, sizeof(*e), 1, fs->fp) != 1)
        return -EIO;
    return 0;
}

int qfst_find(qfst *fs, const char *name, qfst_direntry *e)
{
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        int rc = qfst_read_entry(fs, i, e);
        if (rc < 0)
            return rc;
        /*
        ** Only in-use entries can match. strncmp with the field size
        ** can't run past the end of a damaged entry with no NUL.
        */
        if (qfst_entry_in_use(e) &&
            strncmp(e->filename, name, sizeof(e->filename)) == 0)
            return i;
    }
    return -ENOENT;
}

int qfst_read_block(qfst *fs, uint16_t b, uint8_t *buf, uint32_t len)
{
    if (b >= fs->sb.total_blocks || len > fs->sb.bytes_per_block)
        return -EUCLEAN;
    if (fseek(fs->fp, qfst_block_offset(fs, b), SEEK_SET) != 0 ||
        fread(buf, 1, len, fs->fp) != len)
        return -EIO;
    return 0;
}

int qfst_write_block(qfst *fs, uint16_t b, const uint8_t *buf, uint32_t len)
{
    if (b == 0 || b >= fs->sb.total_blocks ||
        len > fs->sb.bytes_per_block)
        return -EUCLEAN;
    if (fseek(fs->fp, qfst_block_offset(fs, b), SEEK_SET) != 0 ||
        fwrite(buf, 1, len, fs->fp) != len)
        return -EIO;
    return 0;
}

/* ================================================================== */
/* PART 2: YOUR WORK                                                   */
/* ================================================================== */
/*
** Write these five functions. read_file, write_file, delete_file, and
** undelete_file already call them, so each program starts working as soon
** as the function it needs is done. Useful pieces from Part 1:
**   fs->fat[b]                 the FAT entry of block b (in memory)
**   fs->sb                     the superblock (in memory)
**   fs->dirty = 1              "the FAT or superblock changed": qfst_sync
**                              and qfst_close write them back only if set
**   qfst_sync(fs)              write the FAT and superblock now
**   qfst_blocks_needed(fs, s)  ceil(s / B)
**   qfst_read_block / qfst_write_block / qfst_read_entry /
**   qfst_write_entry / qfst_find / qfst_name_valid / qfst_entry_in_use
** Return negative errno values exactly as qfst.h describes.
*/

/*
** TODO: qfst_chain (spec "Storing a File"; used by read_file and
** delete_file, and the model for check_qfs).
** Starting at e->starting_block, follow the FAT for exactly
** n = ceil(file_size / B) blocks and store their numbers in a malloc'd
** array. Check every step and return -EUCLEAN if:
**   - a block number is 0 (reserved) or >= total_blocks,
**   - a block's FAT entry is 0x0000 (free),
**   - a block is visited twice (a loop), or
**   - 0xFFFF appears before the last block, or the last block's entry
**     isn't 0xFFFF.
** An empty file has n = 0: still malloc at least 1 entry so the caller
** can always free() it.
*/
int qfst_chain(qfst *fs, const qfst_direntry *e, uint16_t **blocks,
               uint32_t *n)
{
    uint32_t B = fs->sb.bytes_per_block;
    uint32_t count = e->file_size / B + (e->file_size % B != 0);
    if (count > (uint32_t)fs->sb.total_blocks - 1)
        return -EUCLEAN;

    uint16_t *chain = malloc((count == 0 ? 1 : count) * sizeof(*chain));
    if (chain == NULL)
        return -ENOMEM;

    if (count == 0) {
        if (e->starting_block != QFST_NO_BLOCK) {
            free(chain);
            return -EUCLEAN;
        }
        *blocks = chain;
        *n = 0;
        return 0;
    }

    uint8_t *seen = calloc(fs->sb.total_blocks, sizeof(*seen));
    if (seen == NULL) {
        free(chain);
        return -ENOMEM;
    }

    uint16_t block = e->starting_block;
    for (uint32_t i = 0; i < count; i++) {
        if (block == 0 || block >= fs->sb.total_blocks || seen[block] ||
            fs->fat[block] == QFST_FAT_FREE) {
            free(seen);
            free(chain);
            return -EUCLEAN;
        }
        seen[block] = 1;
        chain[i] = block;

        uint16_t next = fs->fat[block];
        if (i + 1 == count) {
            if (next != QFST_FAT_END) {
                free(seen);
                free(chain);
                return -EUCLEAN;
            }
        } else {
            if (next == QFST_FAT_END || next == QFST_FAT_RESERVED ||
                next == QFST_FAT_FREE || next >= fs->sb.total_blocks) {
                free(seen);
                free(chain);
                return -EUCLEAN;
            }
            block = next;
        }
    }

    free(seen);
    *blocks = chain;
    *n = count;
    return 0;
}

/*
** qfst_read_data (used by read_file, and by a FUSE read).
** Copy up to `size` bytes of the file, starting `offset` bytes in, into
** buf; return how many were copied (0 at or past the end of the file).
** Byte pos of the file is byte pos % B of block chain[pos / B]. Never
** copy past file_size.
*/
long qfst_read_data(qfst *fs, const qfst_direntry *e, uint32_t offset,
                    uint32_t size, uint8_t *buf)
{
    /* Nothing to read at or past the end; never read beyond file_size. */
    if (offset >= e->file_size)
        return 0;
    if (size > e->file_size - offset)
        size = e->file_size - offset;

    /*
    ** qfst_chain lists the file's blocks in order and checks every step
    ** (bad block number, free block, loop, wrong length), so a damaged
    ** chain is reported as -EUCLEAN instead of being read. With the list,
    ** byte pos of the file is simply byte pos % B of block chain[pos / B].
    */
    uint16_t *chain;
    uint32_t n;
    int rc = qfst_chain(fs, e, &chain, &n);
    if (rc < 0)
        return rc;

    /*
    ** Copy block by block. The first piece may start in the middle of a
    ** block (offset % B != 0) and the last may end in the middle of one,
    ** so each piece is at most the rest of its block. qfst_read_block
    ** always reads from the start of a block, so seek directly to the
    ** byte inside the block instead.
    */
    uint32_t B = fs->sb.bytes_per_block;
    uint32_t done = 0;
    while (done < size) {
        uint32_t pos = offset + done;            /* byte of the file */
        uint32_t in_block = pos % B;              /* byte in its block */
        uint32_t len = B - in_block;
        if (len > size - done)
            len = size - done;
        long where = qfst_block_offset(fs, chain[pos / B]) + in_block;
        if (fseek(fs->fp, where, SEEK_SET) != 0 ||
            fread(buf + done, 1, len, fs->fp) != len) {
            free(chain);
            return -EIO;
        }
        done += len;
    }

    free(chain);
    return (long)done;
}

/*
** qfst_add (spec "Operations: Add a file"; used by write_file).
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
    qfst_direntry e;
    int rc;

    /* ---- Step 1: every check, before anything is written ---- */

    if (!qfst_name_valid(name))
        return -EINVAL;

    /* qfst_find matches only in-use entries, so a deleted file's old
    ** name doesn't stop a new file from taking that name. */
    rc = qfst_find(fs, name, &e);
    if (rc >= 0)
        return -EEXIST;
    if (rc != -ENOENT)
        return rc;                      /* a read error, not "not found" */

    /*
    ** Choose the entry: the first never-used one, and only if there is
    ** none, the first deleted one. Preferring never-used entries keeps
    ** deleted ones -- and the chance to undelete them -- as long as
    ** possible, so a deleted entry early in the table must not win over a
    ** never-used one later. The loop can stop at the first never-used
    ** entry, since nothing after it can beat it.
    */
    int unused = -1, deleted = -1;
    for (int i = 0; i < QFST_NUM_ENTRIES && unused < 0; i++) {
        if ((rc = qfst_read_entry(fs, i, &e)) < 0)
            return rc;
        unsigned char first = (unsigned char)e.filename[0];
        if (first == QFST_ENTRY_UNUSED)
            unused = i;
        else if (first == QFST_ENTRY_DELETED && deleted < 0)
            deleted = i;
    }
    int index = (unused >= 0) ? unused : deleted;
    if (index < 0)
        return -ENOSPC;                 /* the directory is full */

    /*
    ** Choose the blocks: the n lowest-numbered free ones. The FAT is the
    ** only record of which blocks are free (a QFS-T data block has no
    ** flag byte), and the search starts at 1 because block 0 is reserved.
    ** blocks always gets at least one element so it can always be freed.
    */
    uint32_t n = qfst_blocks_needed(fs, size);
    uint16_t *blocks = malloc((n > 0 ? n : 1) * sizeof(*blocks));
    if (blocks == NULL)
        return -ENOMEM;
    uint32_t found = 0;
    for (uint32_t b = 1; b < fs->sb.total_blocks && found < n; b++)
        if (fs->fat[b] == QFST_FAT_FREE)
            blocks[found++] = (uint16_t)b;
    if (found < n) {
        free(blocks);
        return -ENOSPC;                 /* not enough free blocks */
    }

    /* ---- Step 2a: the data ---- */

    /*
    ** Block i holds bytes i*B .. i*B + B-1 of the file. Every block but
    ** the last is full; the last gets only the bytes that remain, so the
    ** rest of that block keeps whatever it held before (spec: "only the
    ** file's bytes are written"). If a write fails here, only blocks the
    ** FAT still calls free have changed, so the file system is unchanged.
    */
    uint32_t B = fs->sb.bytes_per_block;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t offset = i * B;
        uint32_t len = (size - offset < B) ? size - offset : B;
        if ((rc = qfst_write_block(fs, blocks[i], data + offset, len)) < 0)
            goto out;
    }

    /* ---- Step 2b: the chain, written to the image now ---- */

    /*
    ** Each block's FAT entry names the next block, and the last one ends
    ** the chain. Syncing before the directory entry exists means a crash
    ** between the two leaves lost blocks (wasted space that check_qfs
    ** reports) rather than an entry pointing at blocks the FAT calls free.
    */
    for (uint32_t i = 0; i < n; i++)
        fs->fat[blocks[i]] = (i + 1 < n) ? blocks[i + 1] : QFST_FAT_END;
    fs->sb.available_blocks -= n;
    fs->dirty = 1;
    if ((rc = qfst_sync(fs)) < 0)
        goto out;

    /* ---- Step 2c: the directory entry, then its count ---- */

    /*
    ** memset first: a reused deleted entry may hold a longer old name,
    ** and none of its bytes may survive after the new name's NUL. It also
    ** sets owner_id and group_id to 0. The name fits with room for its
    ** NUL, because qfst_name_valid allows at most 22 characters.
    */
    memset(&e, 0, sizeof(e));
    memcpy(e.filename, name, strlen(name));
    e.permissions    = permissions;
    e.starting_block = (n > 0) ? blocks[0] : QFST_NO_BLOCK;
    e.file_size      = size;
    if ((rc = qfst_write_entry(fs, index, &e)) < 0)
        goto out;

    fs->sb.available_direntries -= 1;
    fs->dirty = 1;                      /* qfst_close writes it back */
    rc = index;

out:
    free(blocks);
    return rc;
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
    qfst_direntry entry;
    int index = qfst_find(fs, name, &entry);
    if (index < 0)
        return index;

    uint16_t *blocks;
    uint32_t count;
    int rc = qfst_chain(fs, &entry, &blocks, &count);
    if (rc < 0)
        return rc;

    entry.filename[0] = (char)QFST_ENTRY_DELETED;
    rc = qfst_write_entry(fs, index, &entry);
    if (rc == 0) {
        for (uint32_t i = 0; i < count; i++)
            fs->fat[blocks[i]] = QFST_FAT_FREE;
        fs->sb.available_blocks += count;
        fs->sb.available_direntries++;
        fs->dirty = 1;
    }

    free(blocks);
    return rc;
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
    if (!qfst_name_valid(name))
        return -EINVAL;

    qfst_direntry entry;
    int found = qfst_find(fs, name, &entry);
    if (found >= 0)
        return -EEXIST;
    if (found != -ENOENT)
        return found;

    size_t name_len = strlen(name);
    int matched = 0;
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        int rc = qfst_read_entry(fs, i, &entry);
        if (rc < 0)
            return rc;
        if ((unsigned char)entry.filename[0] != QFST_ENTRY_DELETED)
            continue;

        size_t stored_len = strnlen(entry.filename + 1,
                                    sizeof(entry.filename) - 1) + 1;
        if (stored_len != name_len ||
            memcmp(entry.filename + 1, name + 1, name_len - 1) != 0)
            continue;
        matched = 1;

        uint32_t count = entry.file_size / fs->sb.bytes_per_block +
            (entry.file_size % fs->sb.bytes_per_block != 0);
        uint32_t start = entry.starting_block;
        if (count != 0 &&
            (start == 0 || start >= fs->sb.total_blocks ||
             count > fs->sb.total_blocks - start))
            continue;

        int available = 1;
        for (uint32_t j = 0; j < count; j++) {
            if (fs->fat[start + j] != QFST_FAT_FREE) {
                available = 0;
                break;
            }
        }
        if (!available)
            continue;

        for (uint32_t j = 0; j < count; j++)
            fs->fat[start + j] =
                (j + 1 == count) ? QFST_FAT_END : (uint16_t)(start + j + 1);
        fs->sb.available_blocks -= count;
        fs->dirty = 1;
        rc = qfst_sync(fs);
        if (rc < 0)
            return rc;

        entry.filename[0] = name[0];
        rc = qfst_write_entry(fs, i, &entry);
        if (rc < 0)
            return rc;
        fs->sb.available_direntries--;
        fs->dirty = 1;
        return i;
    }

    return matched ? -EBUSY : -ENOENT;
}
