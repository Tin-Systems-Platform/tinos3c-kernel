#include "vfs.h"

#include <lib/std/stdlib.h>

#define VFS_MAX_FILESYSTEMS 8U
#define VFS_MAX_MOUNTS 16U

struct vfs_mount_entry {
    char path[VFS_PATH_MAX + 1U];
    struct superblock *superblock;
};

static const struct filesystem_type *filesystems[VFS_MAX_FILESYSTEMS];
static uint32_t filesystem_count;
static struct superblock *root_superblock;
static struct vfs_mount_entry mounts[VFS_MAX_MOUNTS];
static uint32_t mount_count;

int vfs_normalize_path(const struct vfs_context *context, const char *path,
                       char *result);
int vfs_resolve_path(struct vfs_context *context, const char *path,
                     struct inode **result);

/** Reset the VFS registry before filesystems are registered or mounted.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
void vfs_init(void)
{
    if (root_superblock != 0)
        return;

    filesystem_count = 0;
    mount_count = 0;

    for (uint32_t i = 0; i < VFS_MAX_FILESYSTEMS; ++i)
        filesystems[i] = 0;
    for (uint32_t i = 0; i < VFS_MAX_MOUNTS; ++i) {
        mounts[i].path[0] = 0;
        mounts[i].superblock = 0;
    }
}

/** Compare two null-terminated strings without relying on hosted libc.
 * @param left First string.
 * @param right Second string.
 * @return Nonzero when the strings are equal.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int vfs_string_equal(const char *left, const char *right)
{
    if (left == 0 || right == 0)
        return 0;

    while (*left != 0 && *left == *right) {
        ++left;
        ++right;
    }

    return *left == 0 && *right == 0;
}

/** Find a filesystem implementation by its registered name.
 * @param name Filesystem name.
 * @return Registered filesystem or NULL.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static const struct filesystem_type *vfs_find_filesystem(const char *name)
{
    for (uint32_t i = 0; i < filesystem_count; ++i)
        if (vfs_string_equal(filesystems[i]->name, name))
            return filesystems[i];

    return 0;
}

/** Register a filesystem implementation by name.
 * @param fs_type Filesystem type with mount operations.
 * @return 0 on success, or -1 for invalid, duplicate, or full registry.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_register_filesystem(const struct filesystem_type *fs_type)
{
    if (fs_type == 0 || fs_type->name == 0 || fs_type->name[0] == 0 ||
        fs_type->mount == 0 || filesystem_count >= VFS_MAX_FILESYSTEMS ||
        vfs_find_filesystem(fs_type->name) != 0)
        return -1;

    filesystems[filesystem_count++] = fs_type;
    return 0;
}

/** Mount a filesystem as the VFS root.
 * @param bdev Registered block device or partition to mount.
 * @param filesystem Name previously registered with vfs_register_filesystem.
 * @return 0 on success, or -1 if mount validation or allocation fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mount_root(struct block_device *bdev, const char *filesystem)
{
    const struct filesystem_type *type;
    struct superblock *sb;

    if (bdev == 0 || !blkdev_is_registered(bdev) || filesystem == 0 ||
        root_superblock != 0 ||
        mount_count >= VFS_MAX_MOUNTS)
        return -1;

    type = vfs_find_filesystem(filesystem);
    if (type == 0)
        return -1;

    sb = (struct superblock *)calloc(1, sizeof(*sb));
    if (sb == 0)
        return -1;

    sb->bdev = bdev;
    sb->fs_type = type;
    if (type->mount(sb) != 0 || sb->root == 0) {
        if (type->unmount != 0)
            type->unmount(sb);
        free(sb);
        return -1;
    }

    root_superblock = sb;
    mounts[mount_count].path[0] = '/';
    mounts[mount_count].path[1] = 0;
    mounts[mount_count].superblock = sb;
    ++mount_count;
    return 0;
}

/** Mount a filesystem at an existing directory path.
 * @param bdev Block device containing the filesystem.
 * @param filesystem Registered filesystem type name.
 * @param mountpoint Existing directory in the mounted namespace.
 * @return 0 on success, or -1 on invalid paths, mount failure, or capacity.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mount(struct block_device *bdev, const char *filesystem,
              const char *mountpoint)
{
    const struct filesystem_type *type;
    struct superblock *sb;
    struct inode *directory;
    char normalized[VFS_PATH_MAX + 1U];

    if (bdev == 0 || !blkdev_is_registered(bdev) || filesystem == 0 ||
        mountpoint == 0 ||
        root_superblock == 0 || mount_count >= VFS_MAX_MOUNTS ||
        vfs_normalize_path(0, mountpoint, normalized) != 0 ||
        normalized[0] == 0 ||
        (normalized[1] == 0 && normalized[0] == '/'))
        return -1;

    for (uint32_t i = 0; i < mount_count; ++i)
        if (vfs_string_equal(mounts[i].path, normalized) ||
            mounts[i].superblock->bdev == bdev)
            return -1;

    if (vfs_resolve_path(0, mountpoint, &directory) != 0)
        return -1;
    if ((directory->mode & VFS_MODE_DIRECTORY) == 0) {
        vfs_inode_release(directory);
        return -1;
    }
    vfs_inode_release(directory);

    type = vfs_find_filesystem(filesystem);
    if (type == 0)
        return -1;
    sb = (struct superblock *)calloc(1, sizeof(*sb));
    if (sb == 0)
        return -1;
    sb->bdev = bdev;
    sb->fs_type = type;
    if (type->mount(sb) != 0 || sb->root == 0) {
        if (type->unmount != 0)
            type->unmount(sb);
        free(sb);
        return -1;
    }

    uint32_t i = 0;
    while (normalized[i] != 0) {
        mounts[mount_count].path[i] = normalized[i];
        ++i;
    }
    mounts[mount_count].path[i] = 0;
    mounts[mount_count].superblock = sb;
    ++mount_count;
    return 0;
}

/** Return the root inode of the active mount.
 * @return Root inode, or NULL when nothing is mounted.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
struct inode *vfs_root_inode(void)
{
    return root_superblock == 0 ? 0 : root_superblock->root;
}

/** Return whether an inode belongs to the mounted root.
 * @param inode Candidate inode.
 * @return Nonzero when the inode is the mounted root.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_inode_is_root(const struct inode *inode)
{
    for (uint32_t i = 0; i < mount_count; ++i)
        if (mounts[i].superblock->root == inode)
            return 1;
    return 0;
}

/** Release a filesystem-owned inode returned by lookup.
 * The mounted root inode is owned by its superblock and is not released here.
 * @param inode Inode to release.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
void vfs_inode_release(struct inode *inode)
{
    if (inode == 0 || vfs_inode_is_root(inode))
        return;

    if (inode->ops != 0 && inode->ops->release != 0)
        inode->ops->release(inode);
    else
        free(inode);
}

/** Return the superblock mounted exactly at a normalized path.
 * @param path Absolute normalized path.
 * @return Superblock mounted there, or NULL when there is no mount.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
struct superblock *vfs_mount_at_path(const char *path)
{
    if (path == 0)
        return 0;
    for (uint32_t i = 0; i < mount_count; ++i)
        if (vfs_string_equal(mounts[i].path, path))
            return mounts[i].superblock;
    return 0;
}

/** Check whether a device is already mounted in the VFS namespace.
 * @param bdev Candidate block device.
 * @return Nonzero when mounted.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_is_device_mounted(struct block_device *bdev)
{
    if (bdev == 0)
        return 0;
    for (uint32_t i = 0; i < mount_count; ++i)
        if (mounts[i].superblock->bdev == bdev)
            return 1;
    return 0;
}

/** Initialize a caller's working directory to the VFS root.
 * @param context Per-caller path context.
 * @return 0 on success, or -1 for a null context.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_context_init(struct vfs_context *context)
{
    if (context == 0)
        return -1;
    context->cwd[0] = '/';
    context->cwd[1] = 0;
    return 0;
}

/** Change a caller's working directory.
 * @param context Per-caller path context.
 * @param path Absolute or working-directory-relative directory path.
 * @return 0 on success, or -1 if the path does not resolve to a directory.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_chdir(struct vfs_context *context, const char *path)
{
    struct inode *inode = 0;
    char normalized[VFS_PATH_MAX + 1U];
    uint32_t length = 0;

    if (context == 0 || vfs_resolve_path(context, path, &inode) != 0 ||
        vfs_normalize_path(context, path, normalized) != 0) {
        if (context != 0 && inode != 0)
            vfs_inode_release(inode);
        return -1;
    }
    if ((inode->mode & VFS_MODE_DIRECTORY) == 0) {
        vfs_inode_release(inode);
        return -1;
    }

    while (normalized[length] != 0)
        ++length;
    for (uint32_t i = 0; i <= length; ++i)
        context->cwd[i] = normalized[i];
    vfs_inode_release(inode);
    return 0;
}

/** Copy a caller's current working directory to a bounded buffer.
 * @param context Per-caller path context.
 * @param buffer Destination including its null terminator.
 * @param size Destination capacity in bytes.
 * @return 0 on success, or -1 for invalid arguments or insufficient capacity.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_getcwd(const struct vfs_context *context, char *buffer, uint32_t size)
{
    uint32_t length = 0;

    if (context == 0 || buffer == 0 || size == 0)
        return -1;
    while (context->cwd[length] != 0) {
        if (++length >= size || length > VFS_PATH_MAX)
            return -1;
    }
    for (uint32_t i = 0; i <= length; ++i)
        buffer[i] = context->cwd[i];
    return 0;
}