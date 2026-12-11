/*
** read_file.c -- Copy a file out of a QFS-T image
**
** Group members: Zachary Nedell          Date: 12/10/26
**
** Usage:   ./read_file <image> <stored_name> <local_name>
**
** Each data block holds B bytes of data, and the next block's number is
** the FAT entry of the current block. The whole chain is checked against
** the FAT BEFORE the local file is created, so a damaged file produces an
** error message and no output file, rather than a partial copy.
*/

#include <stdio.h>
#include <stdlib.h>
#include "qfst.h"

int main(int argc, char *argv[])
{
    if (argc != 4) {
        fprintf(stderr, "Usage: %s <image> <stored_name> <local_name>\n",
                argv[0]);
        return 1;
    }

    FILE *img = fopen(argv[1], "rb");       /* read-only */
    if (img == NULL) {
        perror(argv[1]);
        return 1;
    }

    qfst_superblock sb;
    if (qfst_read_superblock(img, &sb) != 0) {
        fclose(img);
        return 1;
    }

    qfst_direntry e;
    if (qfst_find_file(img, argv[2], &e) < 0) {
        fprintf(stderr, "Error: %s: no such file in %s\n", argv[2],
                argv[1]);
        fclose(img);
        return 1;
    }

    uint16_t *fat = qfst_read_fat(img, &sb);
    if (fat == NULL) {
        fclose(img);
        return 1;
    }

    /* Damaged chain: free block, invalid number, wrong length or end. */
    if (qfst_check_chain(&sb, fat, e.starting_block, e.file_size) != 0) {
        fprintf(stderr, "Error: %s has a damaged block chain\n", argv[2]);
        free(fat);
        fclose(img);
        return 1;
    }

    uint16_t B = sb.bytes_per_block;
    uint8_t *buf = malloc(B);
    if (buf == NULL) {
        perror("malloc");
        free(fat);
        fclose(img);
        return 1;
    }

    FILE *out = fopen(argv[3], "wb");
    if (out == NULL) {
        perror(argv[3]);
        free(buf);
        free(fat);
        fclose(img);
        return 1;
    }

    int status = 0;
    uint32_t remaining = e.file_size;
    uint16_t block = e.starting_block;      /* 0xFFFF only if empty */

    while (remaining > 0) {
        /* The chain was verified, so `block` is a real, in-use block. */
        uint32_t n = (remaining < B) ? remaining : B;
        if (fseek(img, qfst_block_offset(&sb, block), SEEK_SET) != 0 ||
            fread(buf, 1, n, img) != n) {
            fprintf(stderr, "Error: can't read block %u\n", block);
            status = 1;
            break;
        }
        if (fwrite(buf, 1, n, out) != n) {
            perror(argv[3]);
            status = 1;
            break;
        }
        remaining -= n;
        block = fat[block];
    }

    free(buf);
    free(fat);
    if (fclose(out) != 0) {
        perror(argv[3]);
        status = 1;
    }
    fclose(img);
    return status;
}