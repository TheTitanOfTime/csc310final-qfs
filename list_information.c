/*
** list_information.c -- Print a QFS-T image's superblock and directory
**
** Group members: Aurelien Buisine, Kate Francis, Zachary Nedell
** Written by:    Zachary Nedell            Date: 12/10/26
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

/*
** Print one table row. qfst_entry_name() gives a NUL-terminated copy of
** the name and already shows a deleted entry's first byte as '?'.
*/
static void print_row(const qfst_direntry *e)
{
    char name[sizeof(e->filename) + 1];     /* room for our own NUL */
    qfst_entry_name(e, name);

    char start[8];
    if (e->starting_block == QFST_NO_BLOCK)
        strcpy(start, "-");
    else
        snprintf(start, sizeof(start), "%u", e->starting_block);

    printf("%-22s %10u %6s\n", name, e->file_size, start);
}

/* Is this entry deleted (first byte 0xE5)? */
static int is_deleted(const qfst_direntry *e)
{
    return (unsigned char)e->filename[0] == QFST_ENTRY_DELETED;
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <image>\n", argv[0]);
        return 1;
    }

    /* qfst_open checks the magic number and that the version is 2. */
    qfst fs;
    int rc = qfst_open(&fs, argv[1], 0);       /* read-only */
    if (rc < 0) {
        fprintf(stderr, "Error: %s: %s\n", argv[1], qfst_strerror(rc));
        return 1;
    }

    /*
    ** Read the whole directory once, so that it can be scanned twice:
    ** in-use entries first, then deleted ones. Nothing is printed until
    ** every entry has been read, so a read error can't leave a partial
    ** listing.
    */
    qfst_direntry dir[QFST_NUM_ENTRIES];
    int ndeleted = 0;
    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        rc = qfst_read_entry(&fs, i, &dir[i]);
        if (rc < 0) {
            fprintf(stderr, "Error: %s: %s\n", argv[1], qfst_strerror(rc));
            qfst_close(&fs);
            return 1;
        }
        if (is_deleted(&dir[i]))
            ndeleted++;
    }

    char label[sizeof(fs.sb.label) + 1];
    memcpy(label, fs.sb.label, sizeof(fs.sb.label));
    label[sizeof(fs.sb.label)] = '\0';

    /* Values as stored in the superblock, each label padded to 24. */
    printf("%-24s%s\n",       "Label:", label);
    printf("%-24s%u\n",       "Version:", fs.sb.version);
    printf("%-24s%u bytes\n", "Block size:", fs.sb.bytes_per_block);
    printf("%-24s%u\n",       "Total blocks:", fs.sb.total_blocks);
    printf("%-24s%u\n",       "FAT blocks:", fs.sb.fat_blocks);
    printf("%-24s%u\n",       "Free blocks:", fs.sb.available_blocks);
    printf("%-24s%u\n",       "Directory entries:", fs.sb.total_direntries);
    printf("%-24s%u\n",       "Free directory entries:",
           fs.sb.available_direntries);

    printf("\n%-22s %10s %6s\n", "Name", "Size", "Start");
    for (int i = 0; i < QFST_NUM_ENTRIES; i++)
        if (qfst_entry_in_use(&dir[i]))
            print_row(&dir[i]);

    /* The Deleted table and its blank line appear only if needed. */
    if (ndeleted > 0) {
        printf("\n%-22s %10s %6s\n", "Deleted", "Size", "Start");
        for (int i = 0; i < QFST_NUM_ENTRIES; i++)
            if (is_deleted(&dir[i]))
                print_row(&dir[i]);
    }

    qfst_close(&fs);
    return 0;
}
