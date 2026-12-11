/*
** check_qfs.c -- Check a QFS-T image for consistency (like fsck)
**
** CSC310 Operating Systems -- QFS-T final project
** Group members: Aurelien Buisine, Kate Francis, Zachary Nedell
** Written by:    Aurelien Buisine          Date: 12/10/26
**
** Usage:   ./check_qfs <image>
**
** Tests every rule in the spec's "Consistency" section and prints one line
** per problem found, starting with a tag that says which kind it is:
**
**     SUPERBLOCK   a superblock field disagrees with the image size
**     FAT          a FAT entry holds a value it can't hold (bad pointer)
**     DIRECTORY    an invalid or duplicate name, or a damaged unused entry
**     CHAIN        a file's chain is wrong: bad block, free block, loop,
**                  or a length that doesn't match the file's size
**     CROSSLINK    two files' chains share a block
**     LOST         blocks in use that belong to no file ("lost clusters")
**     COUNT        available_blocks or available_direntries is wrong
**
** The last line is "No problems found" or "<n> problem(s) found".
** Exit status: 0 = consistent, 1 = problems found, 2 = couldn't check.
**
** PROVIDED: reading the superblock, FAT, and directory yourself (not
** through qfst_open, which refuses damaged images), choosing a usable
** geometry, report(), the owner[] array, the summary line, and the exit
** status. YOURS: the five TODO sections, one per group of checks.
**
** check_qfs never changes the image: it opens it read-only. It also can't
** use qfst_open() from the library, because qfst_open() refuses images
** whose superblock is damaged -- exactly the images check_qfs must
** examine. So it reads the superblock, FAT, and directory itself.
*/

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qfst.h"

static int problems = 0;

/*
** Report one problem, printf-style, with the tag first. The format
** attribute lets gcc check the arguments as it does for printf.
*/
__attribute__((format(printf, 2, 3)))
static void report(const char *tag, const char *fmt, ...)
{
    va_list ap;
    printf("%s: ", tag);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    problems++;
}

/* Is `b` a legal next-block value: a real block other than block 0? */
static int valid_block(uint32_t b, uint32_t N)
{
    return b >= 1 && b < N;
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <image>\n", argv[0]);
        return 2;
    }
    FILE *fp = fopen(argv[1], "rb");
    if (fp == NULL) {
        perror(argv[1]);
        return 2;
    }
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);

    /* ---------------- 1. Superblock ---------------- */
    qfst_superblock sb;
    if (fseek(fp, 0, SEEK_SET) != 0 || fread(&sb, sizeof(sb), 1, fp) != 1 ||
        sb.fs_type != QFST_MAGIC) {
        fprintf(stderr, "Error: %s is not a QFS image\n", argv[1]);
        fclose(fp);
        return 2;
    }
    if (sb.version != QFST_VERSION) {
        fprintf(stderr, "Error: %s is QFS version %u, not 2\n", argv[1],
                sb.version);
        fclose(fp);
        return 2;
    }

    uint16_t eB, eF, eN;                   /* expected from the size */
    int geom_ok = (qfst_geometry(size, &eB, &eF, &eN) == 0);
    /*
    ** SUPERBLOCK: the whole geometry follows from the image size (spec,
    ** "Block Size, FAT Size, and Block Count"), so each stored field can
    ** be compared with the value computed from the size.
    */
    if (!geom_ok) {
        report("SUPERBLOCK", "the image is %ld bytes, which isn't a legal "
               "QFS-T size", size);
    } else {
        if (sb.bytes_per_block != eB)
            report("SUPERBLOCK", "bytes_per_block is %u, but an image of "
                   "%ld bytes has %u", sb.bytes_per_block, size, eB);
        if (sb.fat_blocks != eF)
            report("SUPERBLOCK", "fat_blocks is %u, but should be %u",
                   sb.fat_blocks, eF);
        if (sb.total_blocks != eN)
            report("SUPERBLOCK", "total_blocks is %u, but should be %u",
                   sb.total_blocks, eN);
    }
    if (sb.total_direntries != QFST_NUM_ENTRIES)
        report("SUPERBLOCK", "total_direntries is %u, not %d",
               sb.total_direntries, QFST_NUM_ENTRIES);

    /*
    ** Decide which geometry to check the rest with. Use the superblock's
    ** if it is usable (legal block size, FAT and data fit in the file);
    ** otherwise fall back to the values computed from the image size.
    */
    uint32_t B = sb.bytes_per_block, F = sb.fat_blocks, N = sb.total_blocks;
    int usable = (B == 512 || B == 1024 || B == 2048) && F > 0 && N >= 2 &&
                 N <= F * B / 2 &&
                 QFST_FAT_OFFSET + (long)(F + N) * B <= size;
    if (!usable) {
        if (!geom_ok) {
            printf("%d problem(s) found\n", problems);
            fclose(fp);
            return 1;                       /* nothing more can be checked */
        }
        B = eB;
        F = eF;
        N = eN;
        printf("(checking the rest using the geometry computed from the "
               "image size)\n");
    }

    /* ---------------- 2. FAT values ---------------- */
    uint32_t fat_entries = F * B / 2;
    uint16_t *fat = malloc((size_t)F * B);
    if (fat == NULL || fseek(fp, QFST_FAT_OFFSET, SEEK_SET) != 0 ||
        fread(fat, B, F, fp) != F) {
        fprintf(stderr, "Error: can't read the FAT\n");
        free(fat);
        fclose(fp);
        return 2;
    }

    /*
    ** FAT: entry 0 must be QFST_FAT_RESERVED. Entries 1 .. N-1 must be
    ** free, end-of-chain, or a real block number; anything else
    ** (including 0xFFFE outside entry 0) is a bad pointer. The spare
    ** entries N .. fat_entries-1 describe no block and must all be 0;
    ** they are counted and reported on one line.
    */
    if (fat[0] != QFST_FAT_RESERVED)
        report("FAT", "entry 0 is 0x%04X, not 0x%04X", fat[0],
               QFST_FAT_RESERVED);
    for (uint32_t b = 1; b < N; b++) {
        uint16_t v = fat[b];
        if (v != QFST_FAT_FREE && v != QFST_FAT_END && !valid_block(v, N))
            report("FAT", "entry %u holds 0x%04X, which isn't a block "
                   "number (bad pointer)", b, v);
    }
    uint32_t spare_nonzero = 0;
    for (uint32_t b = N; b < fat_entries; b++)
        if (fat[b] != 0)
            spare_nonzero++;
    if (spare_nonzero > 0)
        report("FAT", "%u of the entries past the last block (%u) aren't 0",
               spare_nonzero, N - 1);

    /* ---------------- 6. Directory names ---------------- */
    qfst_direntry dir[QFST_NUM_ENTRIES];
    if (fseek(fp, QFST_DIR_OFFSET, SEEK_SET) != 0 ||
        fread(dir, sizeof(qfst_direntry), QFST_NUM_ENTRIES, fp) !=
            QFST_NUM_ENTRIES) {
        fprintf(stderr, "Error: can't read the directory\n");
        free(fat);
        fclose(fp);
        return 2;
    }

    int in_use[QFST_NUM_ENTRIES];
    uint32_t free_entries = 0;
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        const qfst_direntry *e = &dir[i];
        unsigned char first = (unsigned char)e->filename[0];
        in_use[i] = 0;
        if (first == QFST_ENTRY_UNUSED) {
            free_entries++;
            /*
            ** DIRECTORY: a never-used entry must be all zeros. Check the
            ** raw 32 bytes, so that every field is covered.
            */
            const unsigned char *raw = (const unsigned char *)e;
            for (size_t k = 0; k < sizeof(*e); k++) {
                if (raw[k] != 0) {
                    report("DIRECTORY", "entry %d is never-used, but its "
                           "byte %zu isn't 0", i, k);
                    break;
                }
            }
            continue;
        }
        if (first == QFST_ENTRY_DELETED) {
            free_entries++;
            continue;
        }
        in_use[i] = 1;

        /*
        ** DIRECTORY: an in-use name must end in a NUL within its 23
        ** bytes and be a valid name (spec, "Directory Entries").
        ** qfst_entry_name gives a NUL-terminated copy that is safe to
        ** print and to test, even when the entry has no NUL of its own.
        */
        char name[24];
        qfst_entry_name(e, name);
        if (memchr(e->filename, '\0', sizeof(e->filename)) == NULL)
            report("DIRECTORY", "entry %d: name \"%s\" has no NUL "
                   "terminator", i, name);
        else if (!qfst_name_valid(name))
            report("DIRECTORY", "entry %d: \"%s\" isn't a valid name",
                   i, name);

        /* Names are unique among in-use entries. Comparing only with
        ** earlier entries reports each duplicate pair once. */
        for (int j = 0; j < i; j++) {
            if (in_use[j] && strncmp(dir[j].filename, e->filename,
                                     sizeof(e->filename)) == 0) {
                report("DIRECTORY", "entries %d and %d are both named "
                       "\"%s\"", j, i, name);
                break;
            }
        }
    }

    /* ---------------- 3 and 4. Chains and ownership ---------------- */
    /*
    ** owner[b] is the index of the entry whose chain includes block b,
    ** or -1. Walking each chain fills it in; a block that already has a
    ** different owner is cross-linked.
    */
    int *owner = malloc(N * sizeof(int));
    if (owner == NULL) {
        perror("malloc");
        free(fat);
        fclose(fp);
        return 2;
    }
    for (uint32_t b = 0; b < N; b++)
        owner[b] = -1;

    /*
    ** seen[b] is the last entry whose walk visited block b. owner[] alone
    ** can't catch every loop: a cross-linked block keeps its FIRST owner,
    ** so a chain that loops through another file's blocks would never
    ** find its own index in owner[]. seen[] catches that loop as well,
    ** and stops the walk at once instead of reporting the same cross-link
    ** on every trip around it.
    */
    int *seen = malloc(N * sizeof(int));
    if (seen == NULL) {
        perror("malloc");
        free(owner);
        free(fat);
        fclose(fp);
        return 2;
    }
    for (uint32_t b = 0; b < N; b++)
        seen[b] = -1;

    /*
    ** CHAIN and CROSSLINK (spec, "Consistency" rules 3 and 4). For each
    ** in-use entry, walk at most n = ceil(file_size / B) blocks from its
    ** starting block. Every block number is checked before it is used as
    ** an index, and the walk stops at the first CHAIN problem, so a
    ** damaged FAT can't send us outside the arrays or round forever.
    */
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        if (!in_use[i])
            continue;
        char name[24];
        qfst_entry_name(&dir[i], name);

        /* 64-bit, because file_size + B - 1 can overflow 32 bits. */
        uint64_t n = ((uint64_t)dir[i].file_size + B - 1) / B;
        uint32_t b = dir[i].starting_block;

        if (n == 0) {
            if (b != QFST_NO_BLOCK)
                report("CHAIN", "%s: empty file, but its starting block is "
                       "%u, not 0x%04X", name, b, QFST_NO_BLOCK);
            continue;
        }

        for (uint64_t step = 1; ; step++) {
            if (!valid_block(b, N)) {
                report("CHAIN", "%s: block %llu of its chain is %u, which "
                       "isn't a valid block", name,
                       (unsigned long long)step, b);
                break;
            }
            if (fat[b] == QFST_FAT_FREE) {
                report("CHAIN", "%s: its chain reaches block %u, which is "
                       "free", name, b);
                break;
            }
            if (seen[b] == i) {
                report("CHAIN", "%s: its chain loops back to block %u",
                       name, b);
                break;
            }
            seen[b] = i;

            /*
            ** The first file to reach a block owns it; a later file that
            ** reaches it is cross-linked with that owner. Keep walking:
            ** the rest of this chain can have problems of its own (the
            ** handout's example needs CHAIN reported after a CROSSLINK).
            */
            if (owner[b] == -1) {
                owner[b] = i;
            } else {
                char other[24];
                qfst_entry_name(&dir[owner[b]], other);
                report("CROSSLINK", "%s and %s both use block %u", other,
                       name, b);
            }

            /* The n-th block must end the chain, and no earlier one may. */
            uint16_t next = fat[b];
            if (step == n) {
                if (next != QFST_FAT_END)
                    report("CHAIN", "%s: its chain continues past the "
                           "%llu block(s) its size needs", name,
                           (unsigned long long)n);
                break;
            }
            if (next == QFST_FAT_END) {
                report("CHAIN", "%s: its chain ends after %llu block(s), "
                       "but its size needs %llu", name,
                       (unsigned long long)step, (unsigned long long)n);
                break;
            }
            b = next;
        }
    }
    free(seen);

    /*
    ** LOST and COUNT (rules 4 and 5). A block from 1 to N-1 is free if its
    ** FAT entry is 0; one that is in use but that no chain reached is
    ** lost. The lost blocks are listed so the report says which ones,
    ** but only up to the size of lost_list, so a badly damaged FAT can't
    ** produce an enormous line.
    */
    uint32_t free_blocks = 0, lost = 0;
    char lost_list[128] = "";
    size_t used = 0;
    for (uint32_t b = 1; b < N; b++) {
        if (fat[b] == QFST_FAT_FREE) {
            free_blocks++;
        } else if (owner[b] == -1) {
            lost++;
            if (used < sizeof(lost_list) - 16)
                used += snprintf(lost_list + used, sizeof(lost_list) - used,
                                 "%s%u", lost == 1 ? "" : " ", b);
            else if (used < sizeof(lost_list) - 4)
                used += snprintf(lost_list + used, sizeof(lost_list) - used,
                                 " ...");
        }
    }
    if (lost > 0)
        report("LOST", "%u block(s) are in use but belong to no file (%s)",
               lost, lost_list);

    if (sb.available_blocks != free_blocks)
        report("COUNT", "available_blocks is %u, but %u block(s) are free",
               sb.available_blocks, free_blocks);
    if (sb.available_direntries != free_entries)
        report("COUNT", "available_direntries is %u, but %u entries are "
               "free", sb.available_direntries, free_entries);

    if (problems == 0)
        printf("No problems found\n");
    else
        printf("%d problem(s) found\n", problems);

    free(owner);
    free(fat);
    fclose(fp);
    return problems ? 1 : 0;
}
