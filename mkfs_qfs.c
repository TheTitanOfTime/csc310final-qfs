
/* 
** mkfs_qfs.c -- Format a disk image as a QFS-T (version 2) file system
**
** Group members: Zachary Nedell          Date: 12/10/26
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qfst.h"

/* Block size from the size of the whole image; 0 if the image is too big. */
static uint16_t choose_block_size(long image_size)
{
    if (image_size <= 31457280L)        /* up to 30 MiB  */
        return 512;
    if (image_size <= 62914560L)        /* up to 60 MiB  */
        return 1024;
    if (image_size <= QFST_MAX_IMAGE)    /* up to 120 MiB */
        return 2048;
    return 0;
}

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

    uint16_t B = choose_block_size(image_size);
    if (B == 0) {
        fprintf(stderr, "Error: %s is %ld bytes; a QFS-T image can be at "
                "most %ld bytes (120 MiB)\n", argv[1], image_size,
                QFST_MAX_IMAGE);
        fclose(fp);
        return 1;
    }

    /*
    ** Sizes (spec, Section 4):
    **   A = whole blocks after the first 8,192 bytes
    **   F = FAT blocks: the smallest F with F*B >= 2*(A - F), because the
    **       FAT needs one 2-byte entry for each of the N = A - F blocks
    **       that remain once the FAT itself has taken F of the A blocks.
    **       That is F = ceil(2A / (B + 2)).
    **   N = A - F blocks, counting reserved block 0.
    */
    if (image_size < QFST_FAT_OFFSET) {
        fprintf(stderr, "Error: %s is %ld bytes; too small for a QFS-T "
                "image\n", argv[1], image_size);
        fclose(fp);
        return 1;
    }
    long A = (image_size - QFST_FAT_OFFSET) / B;
    long F = (2 * A + B + 1) / (B + 2);
    long N = A - F;
    if (N < 2) {                        /* block 0 and one more block */
        fprintf(stderr, "Error: %s is %ld bytes; too small to hold block "
                "0 and one more block\n", argv[1], image_size);
        fclose(fp);
        return 1;
    }

    /* Superblock. memset so reserved bytes and label padding are 0. */
    qfst_superblock sb;
    memset(&sb, 0, sizeof(sb));
    sb.fs_type              = QFST_MAGIC;
    sb.total_blocks         = (uint16_t)N;
    sb.available_blocks     = (uint16_t)(N - 1);      /* all but block 0 */
    sb.bytes_per_block      = B;
    sb.total_direntries     = QFST_NUM_ENTRIES;
    sb.available_direntries = QFST_NUM_ENTRIES;
    sb.version              = QFST_VERSION;
    sb.fat_blocks           = (uint16_t)F;
    strcpy(sb.label, label);            /* length checked above */

    if (qfst_write_superblock(fp, &sb) != 0) {
        fclose(fp);
        return 1;
    }

    /* Empty the directory: 255 entries of 32 zero bytes. */
    qfst_direntry empty;
    memset(&empty, 0, sizeof(empty));
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        if (qfst_write_entry(fp, i, &empty) != 0) {
            fclose(fp);
            return 1;
        }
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