#ifndef VFS_H
#define VFS_H

#include <lib/std/stdint.h>
#include <hal/blkdev/blkdev.h>

#define VFS_NAME_MAX 255U
#define VFS_PATH_MAX 1024U

#define VFS_MODE_REGULAR 0x8000U
#define VFS_MODE_DIRECTORY 0x4000U

#define VFS_O_RDONLY 0x0000
#define VFS_O_WRONLY 0x0001
#define VFS_O_RDWR   0x0002
#define VFS_O_APPEND 0x0008
#define VFS_O_CREAT  0x0100
#define VFS_O_EXCL   0x0200
#define VFS_O_TRUNC  0x0400

#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

struct inode;
struct superblock;
struct file;

struct vfs_context {
    char cwd[VFS_PATH_MAX + 1U];
};

struct vfs_dirent {
    char name[VFS_NAME_MAX + 1U];
    uint64_t ino;
    uint32_t type;
};

struct vfs_stat {
    uint64_t ino;
    uint64_t size;
    uint32_t mode;
};

struct inode_ops {
    int (*lookup)(struct inode *directory, const char *name,
                  struct inode **result);
    int (*read)(struct inode *inode, uint64_t offset, void *buffer,
                uint32_t count);
    int (*write)(struct inode *inode, uint64_t offset, const void *buffer,
                 uint32_t count);
    int (*create)(struct inode *directory, const char *name, uint32_t mode,
                  struct inode **result);
    int (*truncate)(struct inode *inode, uint64_t size);
    int (*refresh)(struct inode *inode);
    int (*readdir)(struct inode *directory, uint64_t *cursor,
                   struct vfs_dirent *entry);
    void (*release)(struct inode *inode);
};

struct inode {
    uint64_t ino;
    uint64_t size;
    uint32_t mode;
    struct superblock *sb;
    const struct inode_ops *ops;
    void *private_data;
};

struct superblock {
    struct block_device *bdev;
    const struct filesystem_type *fs_type;
    struct inode *root;
    void *private_data;
};

struct filesystem_type {
    const char *name;
    int (*mount)(struct superblock *sb);
    void (*unmount)(struct superblock *sb);
};

struct file {
    struct inode *inode;
    uint64_t offset;
    int flags;
};

/** Initialize the VFS registry before filesystems are registered or mounted.
 * Calls made after a root mount are no-ops.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
void vfs_init(void);

/** Register a filesystem implementation by name.
 * @param fs_type Filesystem type with mount operations.
 * @return 0 on success, or -1 for invalid, duplicate, or full registry.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_register_filesystem(const struct filesystem_type *fs_type);

/** Mount a filesystem as the VFS root.
 * @param bdev Registered block device or partition to mount.
 * @param filesystem Name previously registered with vfs_register_filesystem.
 * @return 0 on success, or -1 if mount validation or allocation fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mount_root(struct block_device *bdev, const char *filesystem);

/** Mount a filesystem at an existing directory path.
 * The block device may be a whole disk or a registered partition device.
 * @param bdev Block device containing the filesystem.
 * @param filesystem Registered filesystem type name.
 * @param mountpoint Existing directory in the mounted namespace.
 * @return 0 on success, or -1 on invalid paths, mount failure, or capacity.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mount(struct block_device *bdev, const char *filesystem,
              const char *mountpoint);

/** Check whether a device is already mounted in the VFS namespace.
 * @param bdev Candidate block device.
 * @return Nonzero when mounted.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_is_device_mounted(struct block_device *bdev);

/** Initialize a caller's working directory to the VFS root.
 * @param context Per-caller path context.
 * @return 0 on success, or -1 for a null context.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_context_init(struct vfs_context *context);

/** Change a caller's working directory.
 * @param context Per-caller path context.
 * @param path Absolute or working-directory-relative directory path.
 * @return 0 on success, or -1 if the path does not resolve to a directory.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_chdir(struct vfs_context *context, const char *path);

/** Copy a caller's current working directory to a bounded buffer.
 * @param context Per-caller path context.
 * @param buffer Destination including its null terminator.
 * @param size Destination capacity in bytes.
 * @return 0 on success, or -1 for invalid arguments or insufficient capacity.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_getcwd(const struct vfs_context *context, char *buffer, uint32_t size);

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
                struct file **result);

/** Open a file or directory relative to the default root context.
 * @param path Path to open.
 * @param flags Access/create/truncate flags.
 * @param result Receives the opened file on success.
 * @return 0 on success, or -1 on failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_open(const char *path, int flags, struct file **result);

/** Read bytes from an open regular file, advancing its position.
 * @param file Open file.
 * @param buffer Writable destination.
 * @param count Maximum number of bytes to read.
 * @return Number of bytes read, zero at EOF, or -1 on invalid input/I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_read(struct file *file, void *buffer, uint32_t count);

/** Write bytes to an open writable file, advancing its position.
 * @param file Open writable file.
 * @param buffer Source bytes.
 * @param count Maximum number of bytes to write.
 * @return Number of bytes written, or -1 on invalid input/I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_write(struct file *file, const void *buffer, uint32_t count);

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
             uint64_t *result);

/** Read the next entry from an open directory.
 * @param file Open directory.
 * @param entry Receives the next directory entry.
 * @return 1 when an entry is returned, 0 at end of directory, or -1 on error.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_readdir(struct file *file, struct vfs_dirent *entry);

/** Close an open file and release its inode.
 * @param file File returned by vfs_open.
 * @return 0 on success, or -1 for a null file.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_close(struct file *file);

/** Resolve a path and return basic inode metadata.
 * @param path Path to inspect.
 * @param result Receives inode number, size, and mode.
 * @return 0 on success, or -1 when the path cannot be resolved.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_stat(const char *path, struct vfs_stat *result);

/** Create a directory at an absolute or context-relative path.
 * @param context Per-caller path context, or NULL to use the root.
 * @param path New directory path.
 * @return 0 on success, or -1 if the parent is missing or the name exists.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mkdir_at(struct vfs_context *context, const char *path);

/** Create a directory relative to the default root context.
 * @param path New directory path.
 * @return 0 on success, or -1 on failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_mkdir(const char *path);

/** Resolve a path using a caller context and return basic inode metadata.
 * @param context Per-caller path context, or NULL to use the root.
 * @param path Path to inspect.
 * @param result Receives inode number, size, and mode.
 * @return 0 on success, or -1 when the path cannot be resolved.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_stat_at(struct vfs_context *context, const char *path,
                struct vfs_stat *result);

/** Release a filesystem-owned inode returned by lookup.
 * The mounted root inode is owned by its superblock and is not released here.
 * @param inode Inode to release.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
void vfs_inode_release(struct inode *inode);

#endif