/*
** qfst_fuse.c -- Mount a QFS-T image in Linux with FUSE (extra credit)
**
** CSC310 Operating Systems -- QFS-T final project
** Group members: Aurelien Buisine, Kate Francis, Zachary Nedell
** Written by:    Kate Francis              Date: 12/10/26
**
** Usage:   ./qfst_fuse [-r] <image> <mountpoint>
**
** Tier 1 (-r): mounts the image read-only (getattr, readdir, open, read,
** statfs). Tier 2 (no -r): also creates, writes whole files, and deletes
** them (create, write, release, unlink, truncate), using the same library
** functions as write_file and delete_file. Runs single-threaded (-s).
*/

#define FUSE_USE_VERSION 31

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include "qfst.h"
#include <fuse3/fuse.h>

typedef struct {
    qfst fs;
    int read_only;
} qfst_fuse_state;

typedef struct {
    char name[QFST_MAX_NAME + 1];
    uint8_t *data;
    size_t size;
    size_t capacity;
    int writable;
    int dirty;
} qfst_fuse_handle;

static qfst_fuse_state *get_state(void)
{
    return fuse_get_context()->private_data;
}

static int path_name(const char *path, const char **name)
{
    if (path[0] != '/' || path[1] == '\0')
        return -EISDIR;
    if (strchr(path + 1, '/') != NULL)
        return -ENOENT;
    *name = path + 1;
    return qfst_name_valid(*name) ? 0 : -EINVAL;
}

static int file_entry(qfst_fuse_state *state, const char *path,
                      qfst_direntry *entry)
{
    const char *name;
    int rc = path_name(path, &name);
    if (rc < 0)
        return rc;
    rc = qfst_find(&state->fs, name, entry);
    return rc < 0 ? rc : 0;
}

static int replace_file(qfst_fuse_state *state, const char *name,
                        const uint8_t *data, uint32_t size)
{
    uint32_t max_size = (uint32_t)state->fs.sb.total_blocks *
                        state->fs.sb.bytes_per_block;
    if (size > max_size)
        return -ENOSPC;

    qfst_direntry old_entry;
    int index = qfst_find(&state->fs, name, &old_entry);
    uint8_t permissions = QFST_DEFAULT_PERMS;
    uint32_t old_blocks = 0;

    if (index >= 0) {
        uint16_t *chain;
        int rc = qfst_chain(&state->fs, &old_entry, &chain, &old_blocks);
        if (rc < 0)
            return rc;
        free(chain);
        permissions = old_entry.permissions;
    } else if (index != -ENOENT) {
        return index;
    }

    uint32_t needed = qfst_blocks_needed(&state->fs, size);
    if (needed > (uint32_t)state->fs.sb.available_blocks + old_blocks)
        return -ENOSPC;

    if (index >= 0) {
        int rc = qfst_delete(&state->fs, name);
        if (rc < 0)
            return rc;
    }
    int rc = qfst_add(&state->fs, name, data, size, permissions);
    if (rc < 0)
        return rc;
    return qfst_sync(&state->fs);
}

static mode_t file_mode(uint8_t permissions)
{
    return (mode_t)(((permissions & 0x01) << 8) |
                    ((permissions & 0x02) << 6) |
                    ((permissions & 0x04) << 3) |
                    ((permissions & 0x08) << 1) |
                    ((permissions & 0x10) >> 2) |
                    ((permissions & 0x20) >> 4));
}

static int qfst_getattr(const char *path, struct stat *st,
                        struct fuse_file_info *fi)
{
    (void)fi;
    qfst_fuse_state *state = get_state();
    memset(st, 0, sizeof(*st));
    if (strcmp(path, "/") == 0) {
        st->st_mode = S_IFDIR | 0755;
        st->st_nlink = 2;
        return 0;
    }

    qfst_direntry entry;
    int rc = file_entry(state, path, &entry);
    if (rc < 0)
        return rc;
    st->st_mode = S_IFREG | file_mode(entry.permissions);
    st->st_nlink = 1;
    st->st_uid = entry.owner_id;
    st->st_gid = entry.group_id;
    st->st_size = entry.file_size;
    st->st_blksize = state->fs.sb.bytes_per_block;
    st->st_blocks = (entry.file_size + 511) / 512;
    return 0;
}

static int qfst_readdir(const char *path, void *buffer,
                        fuse_fill_dir_t filler, off_t offset,
                        struct fuse_file_info *fi,
                        enum fuse_readdir_flags flags)
{
    (void)offset;
    (void)fi;
    (void)flags;
    if (strcmp(path, "/") != 0)
        return -ENOTDIR;

    qfst_fuse_state *state = get_state();
    if (offset <= 0 && filler(buffer, ".", NULL, 1, 0) != 0)
        return 0;
    if (offset <= 1 && filler(buffer, "..", NULL, 2, 0) != 0)
        return 0;

    for (int i = 0; i < QFST_NUM_ENTRIES; i++) {
        off_t next_offset = i + 3;
        if (offset >= next_offset)
            continue;
        qfst_direntry entry;
        int rc = qfst_read_entry(&state->fs, i, &entry);
        if (rc < 0)
            return rc;
        if (qfst_entry_in_use(&entry) &&
            filler(buffer, entry.filename, NULL, next_offset, 0) != 0)
            break;
    }
    return 0;
}

static int qfst_open_file(const char *path, struct fuse_file_info *fi)
{
    qfst_fuse_state *state = get_state();
    const char *name;
    int rc = path_name(path, &name);
    if (rc < 0)
        return rc;

    qfst_direntry entry;
    rc = qfst_find(&state->fs, name, &entry);
    if (rc < 0)
        return rc;

    int writable = (fi->flags & O_ACCMODE) != O_RDONLY;
    if (writable && state->read_only)
        return -EROFS;
    if (writable && !(fi->flags & O_TRUNC))
        return -EOPNOTSUPP;
    if (fi->flags & O_APPEND)
        return -EOPNOTSUPP;

    qfst_fuse_handle *handle = calloc(1, sizeof(*handle));
    if (handle == NULL)
        return -ENOMEM;
    strcpy(handle->name, name);
    handle->writable = writable;
    handle->dirty = writable;
    fi->fh = (uint64_t)(uintptr_t)handle;
    return 0;
}

static int qfst_create(const char *path, mode_t mode,
                       struct fuse_file_info *fi)
{
    (void)mode;
    qfst_fuse_state *state = get_state();
    if (state->read_only)
        return -EROFS;

    const char *name;
    int rc = path_name(path, &name);
    if (rc < 0)
        return rc;
    qfst_fuse_handle *handle = calloc(1, sizeof(*handle));
    if (handle == NULL)
        return -ENOMEM;
    strcpy(handle->name, name);

    rc = qfst_add(&state->fs, name, NULL, 0, QFST_DEFAULT_PERMS);
    if (rc >= 0)
        rc = qfst_sync(&state->fs);
    if (rc < 0) {
        free(handle);
        return rc;
    }
    handle->writable = 1;
    fi->fh = (uint64_t)(uintptr_t)handle;
    return 0;
}

static int qfst_read_file(const char *path, char *buffer, size_t size,
                          off_t offset, struct fuse_file_info *fi)
{
    if (offset < 0)
        return -EINVAL;
    if ((uint64_t)offset > UINT32_MAX)
        return 0;
    if (size > UINT32_MAX)
        size = UINT32_MAX;

    qfst_fuse_state *state = get_state();
    qfst_fuse_handle *handle = fi == NULL ? NULL :
        (qfst_fuse_handle *)(uintptr_t)fi->fh;
    if (handle != NULL && handle->writable) {
        if ((uint64_t)offset >= handle->size)
            return 0;
        size_t available = handle->size - (size_t)offset;
        if (size > available)
            size = available;
        memcpy(buffer, handle->data + offset, size);
        return size > INT_MAX ? INT_MAX : (int)size;
    }

    qfst_direntry entry;
    int rc = file_entry(state, path, &entry);
    if (rc < 0)
        return rc;
    long count = qfst_read_data(&state->fs, &entry, (uint32_t)offset,
                                (uint32_t)size, (uint8_t *)buffer);
    if (count < 0)
        return (int)count;
    return count > INT_MAX ? INT_MAX : (int)count;
}

static int qfst_write_file(const char *path, const char *buffer, size_t size,
                           off_t offset, struct fuse_file_info *fi)
{
    (void)path;
    if (offset < 0 || (uint64_t)offset > UINT32_MAX ||
        size > UINT32_MAX - (uint64_t)offset || size > INT_MAX)
        return -EFBIG;
    qfst_fuse_state *state = get_state();
    if (state->read_only)
        return -EROFS;
    qfst_fuse_handle *handle = (qfst_fuse_handle *)(uintptr_t)fi->fh;
    if (handle == NULL || !handle->writable)
        return -EBADF;
    if ((size_t)offset != handle->size)
        return -EOPNOTSUPP;
    if (size == 0)
        return 0;

    size_t new_size = handle->size + size;
    uint32_t max_size = (uint32_t)state->fs.sb.total_blocks *
                        state->fs.sb.bytes_per_block;
    if (new_size > max_size)
        return -ENOSPC;
    qfst_direntry entry;
    int rc = qfst_find(&state->fs, handle->name, &entry);
    if (rc < 0)
        return rc;
    uint16_t *chain;
    uint32_t old_blocks;
    rc = qfst_chain(&state->fs, &entry, &chain, &old_blocks);
    if (rc < 0)
        return rc;
    free(chain);
    uint32_t needed = qfst_blocks_needed(&state->fs, (uint32_t)new_size);
    if (needed > (uint32_t)state->fs.sb.available_blocks + old_blocks)
        return -ENOSPC;

    if (new_size > handle->capacity) {
        uint8_t *data = realloc(handle->data, new_size);
        if (data == NULL)
            return -ENOMEM;
        handle->data = data;
        handle->capacity = new_size;
    }
    memcpy(handle->data + handle->size, buffer, size);
    handle->size = new_size;
    handle->dirty = 1;
    return (int)size;
}

static int qfst_release_file(const char *path, struct fuse_file_info *fi)
{
    (void)path;
    qfst_fuse_handle *handle = (qfst_fuse_handle *)(uintptr_t)fi->fh;
    if (handle == NULL)
        return 0;
    int rc = 0;
    if (handle->writable && handle->dirty) {
        qfst_fuse_state *state = get_state();
        rc = replace_file(state, handle->name, handle->data,
                          (uint32_t)handle->size);
    }
    free(handle->data);
    free(handle);
    fi->fh = 0;
    return rc;
}

static int qfst_unlink(const char *path)
{
    qfst_fuse_state *state = get_state();
    if (state->read_only)
        return -EROFS;
    const char *name;
    int rc = path_name(path, &name);
    if (rc < 0)
        return rc;
    rc = qfst_delete(&state->fs, name);
    return rc < 0 ? rc : qfst_sync(&state->fs);
}

static int qfst_truncate(const char *path, off_t size,
                         struct fuse_file_info *fi)
{
    (void)fi;
    qfst_fuse_state *state = get_state();
    if (state->read_only)
        return -EROFS;
    if (size != 0)
        return -EOPNOTSUPP;
    const char *name;
    int rc = path_name(path, &name);
    if (rc < 0)
        return rc;
    qfst_direntry entry;
    rc = qfst_find(&state->fs, name, &entry);
    if (rc < 0)
        return rc;
    return replace_file(state, name, NULL, 0);
}

static int qfst_statfs(const char *path, struct statvfs *st)
{
    (void)path;
    qfst_fuse_state *state = get_state();
    memset(st, 0, sizeof(*st));
    st->f_bsize = state->fs.sb.bytes_per_block;
    st->f_frsize = state->fs.sb.bytes_per_block;
    st->f_blocks = state->fs.sb.total_blocks;
    st->f_bfree = state->fs.sb.available_blocks;
    st->f_bavail = state->fs.sb.available_blocks;
    st->f_files = QFST_NUM_ENTRIES;
    st->f_ffree = state->fs.sb.available_direntries;
    st->f_namemax = QFST_MAX_NAME;
    return 0;
}

static const struct fuse_operations operations = {
    .getattr = qfst_getattr,
    .readdir = qfst_readdir,
    .open = qfst_open_file,
    .create = qfst_create,
    .read = qfst_read_file,
    .write = qfst_write_file,
    .release = qfst_release_file,
    .unlink = qfst_unlink,
    .truncate = qfst_truncate,
    .statfs = qfst_statfs,
};

int main(int argc, char *argv[])
{
    int read_only = 0;
    const char *image;
    const char *mountpoint;
    if (argc == 4 && strcmp(argv[1], "-r") == 0) {
        read_only = 1;
        image = argv[2];
        mountpoint = argv[3];
    } else if (argc == 3) {
        image = argv[1];
        mountpoint = argv[2];
    } else {
        fprintf(stderr, "Usage: %s [-r] <image> <mountpoint>\n", argv[0]);
        return 1;
    }

    qfst_fuse_state state;
    memset(&state, 0, sizeof(state));
    state.read_only = read_only;
    int rc = qfst_open(&state.fs, image, !read_only);
    if (rc < 0) {
        fprintf(stderr, "Error: %s: %s\n", image, qfst_strerror(rc));
        return 1;
    }

    char *fuse_argv_rw[] = {argv[0], "-s", (char *)mountpoint, NULL};
    char *fuse_argv_ro[] = {argv[0], "-s", "-o", "ro",
                            (char *)mountpoint, NULL};
    rc = read_only ? fuse_main(5, fuse_argv_ro, &operations, &state) :
                     fuse_main(3, fuse_argv_rw, &operations, &state);
    int close_rc = qfst_close(&state.fs);
    if (close_rc < 0) {
        fprintf(stderr, "Error: %s: %s\n", image, qfst_strerror(close_rc));
        return 1;
    }
    return rc;
}
