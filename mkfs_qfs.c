/*
** mkfs_qfs.c -- Format a disk image as a QFS-T (version 2) file system
**
** Group members: Aurelien Buisine, Kate Francis, Zachary Nedell
** Written by:    Zachary Nedell            Date: 12/10/26
**
** Usage:   ./mkfs_qfs <image> [<label>]
**
** The image must already exist; it is never created, truncated, or
** resized. Formatting:
**   1. writes a version 2 superblock,
**   2. zeroes the directory,
**   3. zeroes the whole FAT and writes 0xFFFE to FAT entry 0.
** No data block is touched (version 1 wrote a flag byte to each one;
** QFS-T blocks have none).
*/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qfst.h"

/* A label is at most 14 characters and has no spaces. */
static int label_is_valid(const char *label)
{
    if (strlen(label) > QFST_MAX_LABEL)
        return 0;
    return strchr(label, ' ') == NULL;
}

int main(int argc, char *argv[])
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s <image> [<label>]\n", argv[0]);
        return 1;
    }

    const char *label = (argc == 3) ? argv[2] : "";
    if (!label_is_valid(label)) {
        fprintf(stderr, "Error: a label is at most %d characters and "
                "has no spaces\n", QFST_MAX_LABEL);
        return 1;
    }

    /* "rb+": read and write an existing file without changing its size. */
    FILE *fp = fopen(argv[1], "rb+");
    if (fp == NULL) {
        perror(argv[1]);
        return 1;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        perror("fseek");
        fclose(fp);
        return 1;
    }
    long image_size = ftell(fp);

    /*
    ** Sizes (spec, Section 4), computed by qfst_geometry():
    **   B = block size, chosen from the image size as in version 1
    **   A = whole blocks after the first 8,192 bytes
    **   F = FAT blocks: the smallest F with F*B >= 2*(A - F), because the
    **       FAT needs one 2-byte entry for each of the N = A - F blocks
    **       that remain once the FAT itself has taken F of the A blocks.
    **       That is F = ceil(2A / (B + 2)).
    **   N = A - F blocks, counting reserved block 0.
    ** Using the library's function means mkfs_qfs and every other
    ** program agree exactly on where the data region starts.
    */
    uint16_t B, F, N;
    int rc = qfst_geometry(image_size, &B, &F, &N);
    if (rc == -EFBIG) {
        fprintf(stderr, "Error: %s is %ld bytes; a QFS-T image can be at "
                "most %ld bytes (120 MiB)\n", argv[1], image_size,
                QFST_MAX_IMAGE);
        fclose(fp);
        return 1;
    }
    if (rc < 0) {                       /* can't hold block 0 + one more */
        fprintf(stderr, "Error: %s is %ld bytes; too small to hold block "
                "0 and one more block\n", argv[1], image_size);
        fclose(fp);
        return 1;
    }

    /* Superblock. memset so reserved bytes and label padding are 0. */
    qfst_superblock sb;
    memset(&sb, 0, sizeof(sb));
    sb.fs_type              = QFST_MAGIC;
    sb.total_blocks         = N;
    sb.available_blocks     = N - 1;    /* all but reserved block 0 */
    sb.bytes_per_block      = B;
    sb.total_direntries     = QFST_NUM_ENTRIES;
    sb.available_direntries = QFST_NUM_ENTRIES;
    sb.version              = QFST_VERSION;
    sb.fat_blocks           = F;
    strcpy(sb.label, label);            /* length checked above */

    if (fseek(fp, 0, SEEK_SET) != 0 ||
        fwrite(&sb, sizeof(sb), 1, fp) != 1) {
        fprintf(stderr, "Error: can't write the superblock\n");
        fclose(fp);
        return 1;
    }

    /*
    ** Empty the directory: 255 entries of 32 zero bytes, which start
    ** right after the superblock, so one write covers all of them.
    */
    qfst_direntry empty[QFST_NUM_ENTRIES];
    memset(empty, 0, sizeof(empty));
    if (fseek(fp, QFST_DIR_OFFSET, SEEK_SET) != 0 ||
        fwrite(empty, sizeof(empty), 1, fp) != 1) {
        fprintf(stderr, "Error: can't write the directory\n");
        fclose(fp);
        return 1;
    }

    /* Zero the whole FAT (F*B bytes), then mark block 0 reserved. */
    size_t fat_bytes = (size_t)F * B;
    uint16_t *fat = calloc(fat_bytes, 1);
    if (fat == NULL) {
        perror("calloc");
        fclose(fp);
        return 1;
    }
    fat[0] = QFST_FAT_RESERVED;
    if (fseek(fp, QFST_FAT_OFFSET, SEEK_SET) != 0 ||
        fwrite(fat, 1, fat_bytes, fp) != fat_bytes) {
        fprintf(stderr, "Error: can't write the FAT\n");
        free(fat);
        fclose(fp);
        return 1;
    }
    free(fat);

    if (fclose(fp) != 0) {
        perror("fclose");
        return 1;
    }
    return 0;
}
