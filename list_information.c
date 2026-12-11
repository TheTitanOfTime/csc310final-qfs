/*
** list_information.c -- Print a QFS-T image's superblock and directory
**
** Group members: Zachary Nedell          Date: 12/10/26
**
** Usage:   ./list_information <image>
**
** Prints the superblock values as stored, then a table of the in-use
** files, then (only if there are any) a table of deleted entries. Both
** tables are in directory-table order. A deleted entry's first byte is
** 0xE5 on disk and is printed as '?'. An empty file's Start shows "-".
*/

#include <stdio.h>
#include <string.h>
#include "qfst.h"

#ifndef QFST_END_OF_CHAIN
#define QFST_END_OF_CHAIN 0xFFFF
#endif

#ifndef QFST_DELETED
#define QFST_DELETED 0xE5
#endif

/* Print one table row; `deleted` replaces the first character by '?'. */
static void print_row(const qfst_direntry *e, int deleted)
{
    char name[sizeof(e->filename) + 1];     /* room for our own NUL */
    memcpy(name, e->filename, sizeof(e->filename));
    name[sizeof(e->filename)] = '\0';
    if (deleted)
        name[0] = '?';

    char start[8];
    if (e->starting_block == QFST_END_OF_CHAIN)
        strcpy(start, "-");
    else
        snprintf(start, sizeof(start), "%u", e->starting_block);

    printf("%-22s %10u %6s\n", name, e->file_size, start);
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <image>\n", argv[0]);
        return 1;
    }

    FILE *fp = fopen(argv[1], "rb");        /* read-only */
    if (fp == NULL) {
        perror(argv[1]);
        return 1;
    }

    qfst_superblock sb;
    if (qfst_read_superblock(fp, &sb) != 0) {
        fclose(fp);
        return 1;
    }

    char label[sizeof(sb.label) + 1];
    memcpy(label, sb.label, sizeof(sb.label));
    label[sizeof(sb.label)] = '\0';

    printf("%-24s%s\n",       "Label:", label);
    printf("%-24s%u\n",       "Version:", sb.version);
    printf("%-24s%u bytes\n", "Block size:", sb.bytes_per_block);
    printf("%-24s%u\n",       "Total blocks:", sb.total_blocks);
    printf("%-24s%u\n",       "FAT blocks:", sb.fat_blocks);
    printf("%-24s%u\n",       "Free blocks:", sb.available_blocks);
    printf("%-24s%u\n",       "Directory entries:", sb.total_direntries);
    printf("%-24s%u\n",       "Free directory entries:",
           sb.available_direntries);

    /*
    ** Read the whole directory once, so that it can be scanned twice:
    ** in-use entries first, then deleted ones.
    */
    qfst_direntry dir[QFST_NUM_ENTRIES];
    int ndeleted = 0;
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        if (qfst_read_entry(fp, i, &dir[i]) != 0) {
            fclose(fp);
            return 1;
        }
        if ((unsigned char)dir[i].filename[0] == (unsigned char)QFST_DELETED)
            ndeleted++;
    }
    fclose(fp);

    printf("\n%-22s %10s %6s\n", "Name", "Size", "Start");
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        unsigned char c = (unsigned char)dir[i].filename[0];
        if (c != '\0' && c != QFST_DELETED)
            print_row(&dir[i], 0);
    }

    if (ndeleted > 0) {
        printf("\n%-22s %10s %6s\n", "Deleted", "Size", "Start");
        for (int i = 0; i < QFST_NUM_ENTRIES; i++)
            if ((unsigned char)dir[i].filename[0] == (unsigned char)QFST_DELETED)
                print_row(&dir[i], 1);
    }
    return 0;
}
