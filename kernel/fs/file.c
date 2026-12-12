#include "vfs.h"

#include <lib/std/stdlib.h>

int vfs_resolve_path(struct vfs_context *context, const char *path,
                     struct inode **result);
int vfs_resolve_parent(struct vfs_context *context, const char *path,
                       struct inode **parent, char *name);

/** Refresh cached inode metadata when the filesystem provides that operation.
 * @param inode Inode to refresh.
 * @return 0 on success, or -1 when filesystem metadata cannot be read.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int vfs_refresh_inode(struct inode *inode)
{
    if (inode == 0)
        return -1;
    if (inode->ops != 0 && inode->ops->refresh != 0)
        return inode->ops->refresh(inode);
    return 0;
}

/** Open a file or directory by absolute or context-relative path.
 * @param context Per-caller path context, or NULL to use the root.
 * @param path Path to open.
 * @param flags Access/create/truncate flags.
 * @param result Receives the opened file on success.
 * @return 0 on success, or -1 for invalid arguments, unsupported access, or lookup failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_open_at(struct vfs_context *context, const char *path, int flags,
                struct file **result)
{
    struct inode *inode;
    struct file *file;
    int access = flags & 0x03;
    int create = (flags & VFS_O_CREAT) != 0;
    int exclusive = (flags & VFS_O_EXCL) != 0;
    int truncate = (flags & VFS_O_TRUNC) != 0;
    int allowed = 0x03 | VFS_O_APPEND | VFS_O_CREAT | VFS_O_EXCL |
                  VFS_O_TRUNC;

    if (path == 0 || result == 0 || (flags & ~allowed) != 0 ||
        access == 0x03 || (exclusive && !create) ||
        ((flags & VFS_O_APPEND) != 0 && access == VFS_O_RDONLY) ||
        (truncate && access == VFS_O_RDONLY))
        return -1;
    *result = 0;
    if (vfs_resolve_path(context, path, &inode) != 0) {
        struct inode *parent;
        char name[VFS_NAME_MAX + 1U];
        if (!create || vfs_resolve_parent(context, path, &parent, name) != 0)
            return -1;
        if (parent->ops == 0 || parent->ops->create == 0 ||
            parent->ops->create(parent, name, VFS_MODE_REGULAR, &inode) != 0) {
            vfs_inode_release(parent);
            return -1;
        }
        vfs_inode_release(parent);
    } else if (create && exclusive) {
        vfs_inode_release(inode);
        return -1;
    }

    if ((inode->mode & VFS_MODE_DIRECTORY) != 0 &&
        (access != VFS_O_RDONLY || truncate)) {
        vfs_inode_release(inode);
        return -1;
    }
    if (truncate && (inode->ops == 0 || inode->ops->truncate == 0 ||
                     inode->ops->truncate(inode, 0) != 0)) {
        vfs_inode_release(inode);
        return -1;
    }

    file = (struct file *)malloc(sizeof(*file));
    if (file == 0) {
        vfs_inode_release(inode);
        return -1;
    }

    file->inode = inode;
    file->offset = (flags & VFS_O_APPEND) != 0 ? inode->size : 0;
    file->flags = flags;
    *result = file;
    return 0;
}

/** Open a file or directory relative to the VFS root.
 * @param path Path to open.
 * @param flags Access/create/truncate flags.
 * @param result Receives the opened file on success.
 * @return 0 on success, or -1 on failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_open(const char *path, int flags, struct file **result)
{
    return vfs_open_at(0, path, flags, result);
}

/** Read bytes from an open regular file, advancing its position.
 * @param file Open file.
 * @param buffer Writable destination.
 * @param count Maximum number of bytes to read.
 * @return Number of bytes read, zero at EOF, or -1 on invalid input/I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_read(struct file *file, void *buffer, uint32_t count)
{
    int read_count;

    if (file == 0 || file->inode == 0 || (count != 0 && buffer == 0) ||
        (file->inode->mode & VFS_MODE_DIRECTORY) != 0 ||
        file->inode->ops == 0 || file->inode->ops->read == 0 ||
        (file->flags & 0x03) == VFS_O_WRONLY)
        return -1;
    if (vfs_refresh_inode(file->inode) != 0)
        return -1;
    if (count == 0 || file->offset >= file->inode->size)
        return 0;

    if (count > 0x7FFFFFFFU)
        count = 0x7FFFFFFFU;
    if ((uint64_t)count > file->inode->size - file->offset)
        count = (uint32_t)(file->inode->size - file->offset);
    read_count = file->inode->ops->read(file->inode, file->offset,
                                        buffer, count);
    if (read_count > 0)
        file->offset += (uint32_t)read_count;
    return read_count;
}

/** Write bytes to an open writable file, advancing its position.
 * @param file Open writable file.
 * @param buffer Source bytes.
 * @param count Maximum number of bytes to write.
 * @return Number of bytes written, or -1 on invalid input/I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_write(struct file *file, const void *buffer, uint32_t count)
{
    int written;
    int access;

    if (file == 0 || file->inode == 0 || (count != 0 && buffer == 0))
        return -1;
    access = file->flags & 0x03;
    if (access == VFS_O_RDONLY || access == 0x03 ||
        (file->inode->mode & VFS_MODE_DIRECTORY) != 0 ||
        file->inode->ops == 0 || file->inode->ops->write == 0)
        return -1;
    if (vfs_refresh_inode(file->inode) != 0)
        return -1;
    if (count > 0x7FFFFFFFU)
        count = 0x7FFFFFFFU;
    if (count == 0)
        return 0;
    if ((file->flags & VFS_O_APPEND) != 0)
        file->offset = file->inode->size;

    written = file->inode->ops->write(file->inode, file->offset,
                                      buffer, count);
    if (written > 0)
        file->offset += (uint32_t)written;
    return written;
}

/** Set an open regular file's byte offset.
 * @param file Open file.
 * @param offset Signed offset relative to whence.
 * @param whence VFS_SEEK_SET, VFS_SEEK_CUR, or VFS_SEEK_END.
 * @param result Receives the resulting absolute offset.
 * @return 0 on success, or -1 for invalid whence, directory, or underflow.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_seek(struct file *file, int64_t offset, int whence,
             uint64_t *result)
{
    uint64_t base;
    uint64_t target;

    if (file == 0 || file->inode == 0 || result == 0 ||
        (file->inode->mode & VFS_MODE_DIRECTORY) != 0)
        return -1;
    if (whence == VFS_SEEK_SET)
        base = 0;
    else if (whence == VFS_SEEK_CUR)
        base = file->offset;
    else if (whence == VFS_SEEK_END) {
        if (vfs_refresh_inode(file->inode) != 0)
            return -1;
        base = file->inode->size;
    } else {
        return -1;
    }

    if (offset < 0) {
        uint64_t magnitude = (uint64_t)(-(offset + 1)) + 1U;
        if (magnitude > base)
            return -1;
        target = base - magnitude;
    } else {
        if ((uint64_t)offset > (uint64_t)-1 - base)
            return -1;
        target = base + (uint64_t)offset;
    }
    file->offset = target;
    *result = target;
    return 0;
}

/** Read the next entry from an open directory.
 * @param file Open directory.
 * @param entry Receives the next directory entry.
 * @return 1 when an entry is returned, 0 at end of directory, or -1 on error.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_readdir(struct file *file, struct vfs_dirent *entry)
{
    if (file == 0 || file->inode == 0 || entry == 0 ||
        (file->inode->mode & VFS_MODE_DIRECTORY) == 0 ||
        file->inode->ops == 0 || file->inode->ops->readdir == 0 ||
        (file->flags & 0x03) == VFS_O_WRONLY)
        return -1;

    return file->inode->ops->readdir(file->inode, &file->offset, entry);
}

/** Close an open file and release its inode.
 * @param file File returned by vfs_open.
 * @return 0 on success, or -1 for a null file.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_close(struct file *file)
{
    if (file == 0)
        return -1;

    vfs_inode_release(file->inode);
    free(file);
    return 0;
}

/** Resolve a path and return basic inode metadata.
 * @param path Path to inspect.
 * @param result Receives inode number, size, and mode.
 * @return 0 on success, or -1 when the path cannot be resolved.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_stat_at(struct vfs_context *context, const char *path,
                struct vfs_stat *result)
{
    struct inode *inode = 0;

    if (result == 0 || vfs_resolve_path(context, path, &inode) != 0 ||
        vfs_refresh_inode(inode) != 0) {
        if (result != 0 && inode != 0)
            vfs_inode_release(inode);
        return -1;
    }

    result->ino = inode->ino;
    result->size = inode->size;
    result->mode = inode->mode;
    vfs_inode_release(inode);
    return 0;
}

/** Resolve a path and return basic inode metadata relative to the root.
 * @param path Path to inspect.
 * @param result Receives inode number, size, and mode.
 * @return 0 on success, or -1 when the path cannot be resolved.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_stat(const char *path, struct vfs_stat *result)
{
    return vfs_stat_at(0, path, result);
}

/** Create a directory at an absolute or context-relative path.
 * @param context Per-caller path context, or NULL to use the root.
 * @param path New directory path.
 * @return 0 on success, or -1 if the parent is missing or the name exists.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mkdir_at(struct vfs_context *context, const char *path)
{
    struct inode *parent;
    struct inode *created = 0;
    char name[VFS_NAME_MAX + 1U];
    int result;

    if (vfs_resolve_parent(context, path, &parent, name) != 0)
        return -1;
    if (parent->ops == 0 || parent->ops->create == 0) {
        vfs_inode_release(parent);
        return -1;
    }
    result = parent->ops->create(parent, name, VFS_MODE_DIRECTORY, &created);
    vfs_inode_release(parent);
    if (result == 0)
        vfs_inode_release(created);
    return result;
}

/** Create a directory relative to the VFS root.
 * @param path New directory path.
 * @return 0 on success, or -1 on failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mkdir(const char *path)
{
    return vfs_mkdir_at(0, path);
}