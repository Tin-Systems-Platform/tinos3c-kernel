#include "vfs.h"

extern struct inode *vfs_root_inode(void);
extern struct superblock *vfs_mount_at_path(const char *path);
extern int vfs_inode_is_root(const struct inode *inode);

/** Normalize an absolute or context-relative path into an absolute path.
 * @param context Base working directory, or NULL to use the root.
 * @param path Input path.
 * @param result Buffer of at least VFS_PATH_MAX + 1 bytes.
 * @return 0 on success, or -1 for invalid or oversized paths.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_normalize_path(const struct vfs_context *context, const char *path,
                       char *result)
{
    uint32_t output_length = 1;
    uint32_t input_length = 0;

    if (path == 0 || result == 0 || path[0] == 0)
        return -1;
    while (path[input_length] != 0) {
        if (++input_length > VFS_PATH_MAX)
            return -1;
    }

    result[0] = '/';
    result[1] = 0;

    if (path[0] != '/' && context != 0 && context->cwd[0] == '/') {
        uint32_t cwd_length = 0;
        while (context->cwd[cwd_length] != 0) {
            if (++cwd_length > VFS_PATH_MAX)
                return -1;
        }
        if (cwd_length > 1) {
            for (uint32_t i = 1; i < cwd_length; ++i)
                result[output_length++] = context->cwd[i];
            result[output_length] = 0;
        }
    }

    while (*path != 0) {
        char component[VFS_NAME_MAX + 1U];
        uint32_t component_length = 0;

        while (*path == '/')
            ++path;
        while (*path != 0 && *path != '/') {
            if (component_length >= VFS_NAME_MAX) {
                return -1;
            }
            component[component_length++] = *path++;
        }
        component[component_length] = 0;
        if (component_length == 0 ||
            (component_length == 1 && component[0] == '.'))
            continue;

        if (component_length == 2 && component[0] == '.' &&
            component[1] == '.') {
            if (output_length > 1) {
                while (output_length > 1 && result[output_length - 1] != '/')
                    --output_length;
                if (output_length > 1)
                    --output_length;
                result[output_length] = 0;
            }
            continue;
        }

        if (output_length > 1)
            result[output_length++] = '/';
        if (output_length + component_length > VFS_PATH_MAX)
            return -1;
        for (uint32_t i = 0; i < component_length; ++i)
            result[output_length++] = component[i];
        result[output_length] = 0;
    }

    return 0;
}

/** Resolve a normalized absolute path and follow its mountpoints.
 * @param normalized Absolute normalized path.
 * @param result Receives a borrowed mount root or owned lookup inode.
 * @return 0 on success, or -1 for lookup failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int vfs_resolve_absolute(const char *normalized,
                                struct inode **result)
{
    struct inode *current = vfs_root_inode();
    int current_owned = 0;
    char traversed[VFS_PATH_MAX + 1U];
    uint32_t traversed_length = 1;
    const char *cursor = normalized + 1;

    if (current == 0)
        return -1;
    traversed[0] = '/';
    traversed[1] = 0;
    while (*cursor != 0) {
        char component[VFS_NAME_MAX + 1U];
        uint32_t length = 0;
        struct inode *next = 0;

        while (*cursor != 0 && *cursor != '/') {
            if (length >= VFS_NAME_MAX) {
                if (current_owned)
                    vfs_inode_release(current);
                return -1;
            }
            component[length++] = *cursor++;
        }
        component[length] = 0;
        if (*cursor == '/')
            ++cursor;

        if ((current->mode & VFS_MODE_DIRECTORY) == 0 ||
            current->ops == 0 || current->ops->lookup == 0 ||
            current->ops->lookup(current, component, &next) != 0 ||
            next == 0) {
            if (current_owned)
                vfs_inode_release(current);
            return -1;
        }
        if (current_owned)
            vfs_inode_release(current);
        current = next;
        current_owned = 1;

        if (traversed_length > 1)
            traversed[traversed_length++] = '/';
        for (uint32_t i = 0; i < length; ++i)
            traversed[traversed_length++] = component[i];
        traversed[traversed_length] = 0;

        struct superblock *mounted = vfs_mount_at_path(traversed);
        if (mounted != 0) {
            vfs_inode_release(current);
            current = mounted->root;
            current_owned = 0;
        }
    }

    if (traversed_length == 1) {
        struct superblock *mounted = vfs_mount_at_path("/");
        if (mounted != 0)
            current = mounted->root;
    }
    *result = current;
    return 0;
}

/** Resolve a path and follow any mountpoints encountered.
 * @param context Base working directory, or NULL to use the root.
 * @param path Absolute or context-relative path.
 * @param result Receives a borrowed mount root or owned lookup inode.
 * @return 0 on success, or -1 for invalid paths or lookup failures.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_resolve_path(struct vfs_context *context, const char *path,
                     struct inode **result)
{
    struct inode *current;
    int current_owned = 0;
    char current_path[VFS_PATH_MAX + 1U];
    const char *cursor;
    uint32_t path_length = 0;
    int trailing_slash;

    if (result == 0 || path == 0 || path[0] == 0)
        return -1;
    *result = 0;
    while (path[path_length] != 0) {
        if (++path_length > VFS_PATH_MAX)
            return -1;
    }
    trailing_slash = path[path_length - 1U] == '/';

    if (path[0] == '/') {
        current = vfs_root_inode();
        current_path[0] = '/';
        current_path[1] = 0;
    } else if (context != 0) {
        uint32_t cwd_length = 0;
        while (context->cwd[cwd_length] != 0) {
            if (++cwd_length > VFS_PATH_MAX)
                return -1;
        }
        if (cwd_length == 0 || context->cwd[0] != '/' ||
            vfs_resolve_absolute(context->cwd, &current) != 0)
            return -1;
        for (uint32_t i = 0; i <= cwd_length; ++i)
            current_path[i] = context->cwd[i];
        current_owned = !vfs_inode_is_root(current);
    } else {
        current = vfs_root_inode();
        current_path[0] = '/';
        current_path[1] = 0;
    }
    if (current == 0)
        return -1;

    cursor = path;
    while (*cursor != 0) {
        char component[VFS_NAME_MAX + 1U];
        uint32_t length = 0;
        struct inode *next;

        while (*cursor == '/')
            ++cursor;
        if (*cursor == 0)
            break;
        while (*cursor != 0 && *cursor != '/') {
            if (length >= VFS_NAME_MAX) {
                if (current_owned)
                    vfs_inode_release(current);
                return -1;
            }
            component[length++] = *cursor++;
        }
        component[length] = 0;

        if (length == 1 && component[0] == '.') {
            if ((current->mode & VFS_MODE_DIRECTORY) == 0) {
                if (current_owned)
                    vfs_inode_release(current);
                return -1;
            }
            continue;
        }
        if (length == 2 && component[0] == '.' && component[1] == '.') {
            if ((current->mode & VFS_MODE_DIRECTORY) == 0) {
                if (current_owned)
                    vfs_inode_release(current);
                return -1;
            }
            uint32_t current_length = 0;
            while (current_path[current_length] != 0)
                ++current_length;
            if (current_length > 1) {
                while (current_length > 1 &&
                       current_path[current_length - 1U] != '/')
                    --current_length;
                if (current_length > 1)
                    --current_length;
                current_path[current_length] = 0;
                if (vfs_resolve_absolute(current_path, &next) != 0) {
                    if (current_owned)
                        vfs_inode_release(current);
                    return -1;
                }
                if (current_owned)
                    vfs_inode_release(current);
                current = next;
                current_owned = !vfs_inode_is_root(current);
            }
            continue;
        }

        if ((current->mode & VFS_MODE_DIRECTORY) == 0 ||
            current->ops == 0 || current->ops->lookup == 0 ||
            current->ops->lookup(current, component, &next) != 0 ||
            next == 0) {
            if (current_owned)
                vfs_inode_release(current);
            return -1;
        }
        if (current_owned)
            vfs_inode_release(current);
        current = next;
        current_owned = 1;

        uint32_t current_length = 0;
        while (current_path[current_length] != 0)
            ++current_length;
        if (current_length > 1)
            current_path[current_length++] = '/';
        if (current_length + length > VFS_PATH_MAX) {
            if (current_owned)
                vfs_inode_release(current);
            return -1;
        }
        for (uint32_t i = 0; i < length; ++i)
            current_path[current_length++] = component[i];
        current_path[current_length] = 0;

        struct superblock *mounted = vfs_mount_at_path(current_path);
        if (mounted != 0) {
            vfs_inode_release(current);
            current = mounted->root;
            current_owned = 0;
        }
    }

    if (trailing_slash && (current->mode & VFS_MODE_DIRECTORY) == 0) {
        if (current_owned)
            vfs_inode_release(current);
        return -1;
    }
    *result = current;
    return 0;
}

/** Resolve the parent directory and final path component.
 * @param context Base working directory, or NULL to use the root.
 * @param path Input path.
 * @param parent Receives the parent inode.
 * @param name Receives the final component.
 * @return 0 on success, or -1 for root paths or missing parents.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int vfs_resolve_parent(struct vfs_context *context, const char *path,
                       struct inode **parent, char *name)
{
    uint32_t length = 0;
    uint32_t start;
    char parent_path[VFS_PATH_MAX + 1U];

    if (path == 0 || parent == 0 || name == 0 || path[0] == 0)
        return -1;
    while (path[length] != 0) {
        if (++length > VFS_PATH_MAX)
            return -1;
    }
    if (path[length - 1U] == '/')
        return -1;

    start = length;
    while (start != 0 && path[start - 1U] != '/')
        --start;
    uint32_t name_length = length - start;
    if (name_length == 0 || name_length > VFS_NAME_MAX ||
        (name_length == 1 && path[start] == '.') ||
        (name_length == 2 && path[start] == '.' && path[start + 1U] == '.'))
        return -1;
    for (uint32_t i = 0; i < name_length; ++i)
        name[i] = path[start + i];
    name[name_length] = 0;

    if (start == 0) {
        parent_path[0] = '.';
        parent_path[1] = 0;
    } else if (start == 1 && path[0] == '/') {
        parent_path[0] = '/';
        parent_path[1] = 0;
    } else {
        uint32_t parent_length = start - 1U;
        for (uint32_t i = 0; i < parent_length; ++i)
            parent_path[i] = path[i];
        parent_path[parent_length] = 0;
    }
    return vfs_resolve_path(context, parent_path, parent);
}