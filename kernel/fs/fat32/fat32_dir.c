#include "fat32.h"

#include <lib/std/stdlib.h>

static uint8_t fat32_lfn_checksum(const uint8_t short_name[11]);

/** Decode a little-endian 16-bit value.
 * @param bytes Two source bytes.
 * @return Decoded value.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static uint16_t fat32_dir_le16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

/** Decode a little-endian 32-bit value.
 * @param bytes Four source bytes.
 * @return Decoded value.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static uint32_t fat32_dir_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/** Convert an ASCII character to uppercase for FAT's case-insensitive lookup.
 * @param character Input character.
 * @return Uppercase ASCII character where applicable.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static char fat32_upper(char character)
{
    if (character >= 'a' && character <= 'z')
        return (char)(character - 'a' + 'A');
    return character;
}

/** Compare a FAT name with a requested path component, ignoring ASCII case.
 * @param left FAT directory name.
 * @param right Requested name.
 * @return Nonzero when names match.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_name_equal(const char *left, const char *right)
{
    if (left == 0 || right == 0)
        return 0;
    while (*left != 0 && *right != 0 &&
           fat32_upper(*left) == fat32_upper(*right)) {
        ++left;
        ++right;
    }
    return *left == 0 && *right == 0;
}

/** Append one UTF-16 LFN code unit as a bounded ASCII character.
 * Non-ASCII names are preserved with '?' because VFS names are byte strings.
 * @param name Destination name buffer.
 * @param position Character position.
 * @param code_unit UTF-16 character.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static void fat32_lfn_character(char *name, uint32_t position,
                                uint16_t code_unit)
{
    if (position >= VFS_NAME_MAX)
        return;
    if (code_unit == 0 || code_unit == 0xFFFFU)
        name[position] = 0;
    else
        name[position] = code_unit < 0x80U ? (char)code_unit : '?';
}

/** Build a display name from an 8.3 FAT short directory entry.
 * @param entry Raw 32-byte directory entry.
 * @param name Receives a null-terminated name.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static void fat32_short_name(const uint8_t *entry, char *name)
{
    uint32_t out = 0;
    uint32_t base_end = 8;
    uint32_t extension_end = 3;

    while (base_end != 0 && entry[base_end - 1] == ' ')
        --base_end;
    for (uint32_t i = 0; i < base_end; ++i)
        name[out++] = i == 0 && entry[i] == 0x05U ?
                      (char)0xE5U : (char)entry[i];
    while (extension_end != 0 && entry[8 + extension_end - 1] == ' ')
        --extension_end;
    if (extension_end != 0) {
        name[out++] = '.';
        for (uint32_t i = 0; i < extension_end; ++i)
            name[out++] = (char)entry[8 + i];
    }
    name[out] = 0;
}

/** Read a directory entry by visible-entry index, decoding LFN and short names.
 * @param directory FAT directory inode.
 * @param cursor Visible entry index and output next index.
 * @param record Receives the selected entry.
 * @return 1 when found, 0 at directory end, or -1 for I/O/corruption.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_read_directory_entry(struct inode *directory, uint64_t *cursor,
                               struct fat32_dir_record *record)
{
    struct fat32_inode_data *directory_data;
    struct fat32_volume *volume;
    uint32_t cluster;
    uint64_t visible_index = 0;
    char long_name[VFS_NAME_MAX + 1U];
    int lfn_active = 0;
    uint8_t expected_lfn_sequence = 0;
    uint8_t long_name_checksum = 0;

    if (directory == 0 || cursor == 0 || record == 0 ||
        directory->sb == 0 || directory->sb->private_data == 0 ||
        directory->private_data == 0 ||
        (directory->mode & VFS_MODE_DIRECTORY) == 0)
        return -1;

    directory_data = (struct fat32_inode_data *)directory->private_data;
    volume = (struct fat32_volume *)directory->sb->private_data;
    cluster = directory_data->first_cluster;
    if (cluster < 2 || cluster - 2U >= volume->cluster_count)
        return -1;
    for (uint32_t clusters_seen = 0;
         clusters_seen < volume->cluster_count; ++clusters_seen) {
        uint32_t first_sector;
        if (fat32_cluster_sector(volume, cluster, &first_sector) != 0)
            return -1;

        for (uint32_t sector_index = 0;
             sector_index < volume->sectors_per_cluster; ++sector_index) {
            uint8_t sector[BLKDEV_SECTOR_SIZE];
            if (blkdev_read(directory->sb->bdev,
                            first_sector + sector_index, sector) != 0)
                return -1;

            for (uint32_t offset = 0; offset < BLKDEV_SECTOR_SIZE;
                 offset += 32U) {
                const uint8_t *entry = sector + offset;
                uint8_t attributes = entry[11];

                if (entry[0] == 0)
                    return 0;
                if (entry[0] == 0xE5U) {
                    lfn_active = 0;
                    expected_lfn_sequence = 0;
                    continue;
                }

                if (attributes == 0x0FU) {
                    uint8_t sequence = entry[0] & 0x1FU;
                    uint32_t base;
                    static const uint8_t positions[13] = {
                        1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
                    };

                    if ((entry[0] & 0x40U) != 0) {
                        for (uint32_t i = 0; i <= VFS_NAME_MAX; ++i)
                            long_name[i] = 0;
                        lfn_active = sequence != 0 &&
                                     sequence <= FAT32_MAX_LFN_ENTRIES;
                        expected_lfn_sequence = sequence;
                        long_name_checksum = entry[13];
                    }
                    if (lfn_active && sequence == expected_lfn_sequence &&
                        entry[12] == 0 && fat32_dir_le16(entry + 26) == 0 &&
                        entry[13] == long_name_checksum) {
                        base = ((uint32_t)sequence - 1U) * 13U;
                        for (uint32_t i = 0; i < 13; ++i)
                            fat32_lfn_character(
                                long_name, base + i,
                                fat32_dir_le16(entry + positions[i]));
                        --expected_lfn_sequence;
                    } else {
                        lfn_active = 0;
                        expected_lfn_sequence = 0;
                    }
                    continue;
                }

                if ((attributes & 0x08U) != 0) {
                    lfn_active = 0;
                    expected_lfn_sequence = 0;
                    continue;
                }

                char name[VFS_NAME_MAX + 1U];
                if (lfn_active && expected_lfn_sequence == 0 &&
                    long_name[0] != 0 &&
                    long_name_checksum == fat32_lfn_checksum(entry)) {
                    uint32_t length = 0;
                    while (length < VFS_NAME_MAX && long_name[length] != 0) {
                        name[length] = long_name[length];
                        ++length;
                    }
                    name[length] = 0;
                } else {
                    fat32_short_name(entry, name);
                }
                lfn_active = 0;
                expected_lfn_sequence = 0;
                if (name[0] == 0 || fat32_name_equal(name, ".") ||
                    fat32_name_equal(name, ".."))
                    continue;

                if (visible_index++ != *cursor)
                    continue;

                uint32_t high = fat32_dir_le16(entry + 20);
                uint32_t low = fat32_dir_le16(entry + 26);
                record->first_cluster = ((high << 16) | low) & 0x0FFFFFFFU;
                record->size = fat32_dir_le32(entry + 28);
                record->attributes = attributes;
                record->directory_cluster = cluster;
                record->directory_offset =
                    (uint16_t)(sector_index * BLKDEV_SECTOR_SIZE + offset);
                record->ino = ((uint64_t)cluster << 32) |
                              ((uint64_t)sector_index * BLKDEV_SECTOR_SIZE +
                               offset);
                for (uint32_t i = 0; i <= VFS_NAME_MAX; ++i)
                    record->name[i] = name[i];
                ++*cursor;
                return 1;
            }
        }

        uint32_t next;
        if (fat32_next_cluster(directory, cluster, &next) != 0)
            return -1;
        if (next == 0)
            return 0;
        cluster = next;
    }

    return -1;
}

/** Find a named child in a FAT32 directory and allocate its VFS inode.
 * @param directory Parent directory inode.
 * @param name Child name.
 * @param result Receives the newly allocated inode.
 * @return 0 on success, or -1 when absent, invalid, or allocation fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_lookup_inode(struct inode *directory, const char *name,
                       struct inode **result)
{
    struct fat32_dir_record record;
    uint64_t cursor = 0;
    int status;

    if (directory == 0 || name == 0 || name[0] == 0 || result == 0)
        return -1;
    *result = 0;

    while ((status = fat32_read_directory_entry(directory, &cursor,
                                                 &record)) > 0) {
        if (fat32_name_equal(record.name, name)) {
            struct inode *inode =
                (struct inode *)calloc(1, sizeof(*inode));
            struct fat32_inode_data *data;
            if (inode == 0)
                return -1;
            data = (struct fat32_inode_data *)calloc(1, sizeof(*data));
            if (data == 0) {
                free(inode);
                return -1;
            }
            data->first_cluster = record.first_cluster;
            data->directory_cluster = record.directory_cluster;
            data->directory_offset = record.directory_offset;
            data->attributes = record.attributes;
            inode->ino = record.ino;
            inode->size = record.size;
            inode->mode = (record.attributes & 0x10U) != 0 ?
                          VFS_MODE_DIRECTORY : VFS_MODE_REGULAR;
            inode->sb = directory->sb;
            inode->ops = directory->ops;
            inode->private_data = data;
            *result = inode;
            return 0;
        }
    }
    return -1;
}

/** Adapt a FAT32 directory record to the public VFS directory-entry structure.
 * @param directory Directory inode.
 * @param cursor VFS visible-entry cursor.
 * @param entry Receives the next entry.
 * @return 1 when returned, 0 at end, or -1 on error.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_readdir_inode(struct inode *directory, uint64_t *cursor,
                        struct vfs_dirent *entry)
{
    struct fat32_dir_record record;
    int status;

    if (entry == 0)
        return -1;
    status = fat32_read_directory_entry(directory, cursor, &record);
    if (status <= 0)
        return status;

    entry->ino = record.ino;
    entry->type = (record.attributes & 0x10U) != 0 ?
                  VFS_MODE_DIRECTORY : VFS_MODE_REGULAR;
    for (uint32_t i = 0; i <= VFS_NAME_MAX; ++i)
        entry->name[i] = record.name[i];
    return 1;
}

/** Validate a FAT long filename for creation.
 * @param name Candidate name.
 * @param length Receives its byte length.
 * @return 0 when supported, or -1 for forbidden/unsupported names.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_validate_new_name(const char *name, uint32_t *length)
{
    uint32_t size = 0;
    if (name == 0 || length == 0 || name[0] == 0)
        return -1;
    while (name[size] != 0) {
        char character = name[size];
        if (++size > VFS_NAME_MAX || (uint8_t)character < 0x20U ||
            (uint8_t)character >= 0x7FU || character == '"' ||
            character == '*' || character == '/' || character == ':' ||
            character == '<' || character == '>' || character == '?' ||
            character == '\\' || character == '|')
            return -1;
    }
    if (name[size - 1U] == '.' || name[size - 1U] == ' ' ||
        fat32_name_equal(name, ".") || fat32_name_equal(name, ".."))
        return -1;
    *length = size;
    return 0;
}

/** Calculate the FAT long-name checksum for an 11-byte short name.
 * @param short_name Short-name bytes.
 * @return Long-name checksum.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static uint8_t fat32_lfn_checksum(const uint8_t short_name[11])
{
    uint8_t checksum = 0;
    for (uint32_t i = 0; i < 11; ++i)
        checksum = (uint8_t)(((checksum & 1U) << 7) +
                             (checksum >> 1) + short_name[i]);
    return checksum;
}

/** Compare an 11-byte short name against entries already in a directory.
 * @param directory Directory inode.
 * @param short_name Candidate short name.
 * @return 1 if present, 0 if absent, or -1 on I/O/corruption.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_short_alias_exists(struct inode *directory,
                                    const uint8_t short_name[11])
{
    struct fat32_inode_data *data =
        (struct fat32_inode_data *)directory->private_data;
    struct fat32_volume *volume =
        (struct fat32_volume *)directory->sb->private_data;
    uint32_t cluster = data->first_cluster;

    for (uint32_t seen = 0; seen < volume->cluster_count; ++seen) {
        uint32_t first_sector;
        if (fat32_cluster_sector(volume, cluster, &first_sector) != 0)
            return -1;
        for (uint32_t sector_index = 0;
             sector_index < volume->sectors_per_cluster; ++sector_index) {
            uint8_t sector[BLKDEV_SECTOR_SIZE];
            if (blkdev_read(directory->sb->bdev,
                            first_sector + sector_index, sector) != 0)
                return -1;
            for (uint32_t offset = 0; offset < BLKDEV_SECTOR_SIZE;
                 offset += 32U) {
                const uint8_t *entry = sector + offset;
                if (entry[0] == 0)
                    return 0;
                if (entry[0] == 0xE5U || entry[11] == 0x0FU)
                    continue;
                uint32_t i = 0;
                while (i < 11 && entry[i] == short_name[i])
                    ++i;
                if (i == 11)
                    return 1;
            }
        }
        uint32_t next;
        if (fat32_next_cluster(directory, cluster, &next) != 0)
            return -1;
        if (next == 0)
            return 0;
        cluster = next;
    }
    return -1;
}

/** Generate a collision-free FAT short alias for a long name.
 * @param directory Parent directory.
 * @param name Long filename.
 * @param short_name Receives the 11-byte alias.
 * @return 0 on success, or -1 on lookup/I/O failure or exhausted aliases.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_make_short_alias(struct inode *directory, const char *name,
                                  uint8_t short_name[11])
{
    uint32_t name_length = 0, dot = VFS_NAME_MAX + 1U;
    char base[7] = {0};
    char extension[4] = {0};
    uint32_t base_length = 0, extension_length = 0;

    while (name[name_length] != 0) {
        if (name[name_length] == '.')
            dot = name_length;
        ++name_length;
    }
    uint32_t base_end = dot < name_length ? dot : name_length;
    for (uint32_t i = 0; i < base_end && base_length < 6; ++i) {
        char c = fat32_upper(name[i]);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            base[base_length++] = c;
    }
    if (dot < name_length) {
        for (uint32_t i = dot + 1; i < name_length && extension_length < 3;
             ++i) {
            char c = fat32_upper(name[i]);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                extension[extension_length++] = c;
        }
    }
    if (base_length == 0) {
        base[0] = 'F';
        base[1] = 'I';
        base[2] = 'L';
        base[3] = 'E';
        base_length = 4;
    }

    for (uint32_t serial = 1; serial < 1000000U; ++serial) {
        uint8_t digits[6];
        uint32_t digit_count = 0, value = serial;
        while (value != 0) {
            digits[digit_count++] = (uint8_t)('0' + value % 10U);
            value /= 10U;
        }
        uint32_t prefix = 8U - digit_count - 1U;
        for (uint32_t i = 0; i < 11; ++i)
            short_name[i] = ' ';
        for (uint32_t i = 0; i < prefix && i < base_length; ++i)
            short_name[i] = (uint8_t)base[i];
        short_name[prefix] = '~';
        for (uint32_t i = 0; i < digit_count; ++i)
            short_name[prefix + 1U + i] = digits[digit_count - 1U - i];
        for (uint32_t i = 0; i < extension_length; ++i)
            short_name[8U + i] = (uint8_t)extension[i];

        int exists = fat32_short_alias_exists(directory, short_name);
        if (exists < 0)
            return -1;
        if (exists == 0)
            return 0;
    }
    return -1;
}

/** Find a contiguous run of unused directory slots, extending the cluster chain.
 * @param directory Parent directory.
 * @param needed Number of 32-byte slots required.
 * @param result_cluster Receives the first cluster containing the run.
 * @param result_offset Receives the first byte offset within that cluster.
 * @return 0 on success, or -1 when space cannot be allocated.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_find_free_slots(struct inode *directory, uint32_t needed,
                                 uint32_t *result_cluster,
                                 uint16_t *result_offset,
                                 int *append_only)
{
    struct fat32_inode_data *data =
        (struct fat32_inode_data *)directory->private_data;
    struct fat32_volume *volume =
        (struct fat32_volume *)directory->sb->private_data;
    uint32_t cluster = data->first_cluster;
    uint32_t run_length = 0, run_cluster = 0, run_offset = 0;
    int end_marker_seen = 0;

    *append_only = 0;
    for (uint32_t seen = 0; seen < volume->cluster_count; ++seen) {
        uint32_t first_sector;
        if (fat32_cluster_sector(volume, cluster, &first_sector) != 0)
            return -1;
        for (uint32_t sector_index = 0;
             sector_index < volume->sectors_per_cluster; ++sector_index) {
            uint8_t sector[BLKDEV_SECTOR_SIZE];
            if (blkdev_read(directory->sb->bdev,
                            first_sector + sector_index, sector) != 0)
                return -1;
            for (uint32_t offset = 0; offset < BLKDEV_SECTOR_SIZE;
                 offset += 32U) {
                uint8_t first = sector[offset];
                if (first == 0)
                    end_marker_seen = 1;
                int free_slot = end_marker_seen || first == 0xE5U;
                if (free_slot) {
                    if (run_length == 0) {
                        run_cluster = cluster;
                        run_offset = sector_index * BLKDEV_SECTOR_SIZE +
                                     offset;
                    }
                    if (++run_length == needed) {
                        *result_cluster = run_cluster;
                        *result_offset = (uint16_t)run_offset;
                        *append_only = end_marker_seen;
                        return 0;
                    }
                } else {
                    run_length = 0;
                }
            }
        }

        uint32_t next;
        if (fat32_next_cluster(directory, cluster, &next) != 0)
            return -1;
        if (next == 0) {
            uint32_t new_cluster;
            if (fat32_allocate_cluster(directory->sb, &new_cluster) != 0)
                return -1;
            if (fat32_set_cluster_value(directory->sb, cluster,
                                        new_cluster) != 0) {
                fat32_set_cluster_value(directory->sb, new_cluster, 0);
                return -1;
            }
            next = new_cluster;
        }
        cluster = next;
    }
    return -1;
}

/** Write one 32-byte directory slot at the specified cluster-relative offset.
 * @param directory Parent directory inode.
 * @param cluster Slot's containing cluster.
 * @param offset Slot's byte offset within the cluster.
 * @param bytes Entry data.
 * @return 0 on success, or -1 on invalid location or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_write_directory_slot(struct inode *directory,
                                      uint32_t cluster, uint32_t offset,
                                      const uint8_t bytes[32])
{
    struct fat32_volume *volume =
        (struct fat32_volume *)directory->sb->private_data;
    uint8_t sector[BLKDEV_SECTOR_SIZE];
    uint32_t first_sector;

    if (offset + 32U >
            volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE ||
        fat32_cluster_sector(volume, cluster, &first_sector) != 0)
        return -1;
    uint32_t sector_index = offset / BLKDEV_SECTOR_SIZE;
    uint32_t sector_offset = offset % BLKDEV_SECTOR_SIZE;
    if (blkdev_read(directory->sb->bdev, first_sector + sector_index,
                    sector) != 0)
        return -1;
    for (uint32_t i = 0; i < 32; ++i)
        sector[sector_offset + i] = bytes[i];
    return blkdev_write(directory->sb->bdev, first_sector + sector_index,
                        sector);
}

/** Preserve an end marker after entries appended into unused directory slots.
 * @param directory Parent directory.
 * @param cluster Cluster containing the new short entry.
 * @param offset Offset of the new short entry.
 * @return 0 on success or at chain end, or -1 on I/O/corruption.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_write_end_marker(struct inode *directory, uint32_t cluster,
                                  uint16_t offset)
{
    struct fat32_volume *volume =
        (struct fat32_volume *)directory->sb->private_data;
    uint32_t next_offset = (uint32_t)offset + 32U;
    uint8_t marker[32] = {0};

    if (next_offset == volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE) {
        uint32_t next;
        if (fat32_next_cluster(directory, cluster, &next) != 0)
            return -1;
        if (next == 0)
            return 0;
        cluster = next;
        next_offset = 0;
    }
    return fat32_write_directory_slot(directory, cluster, next_offset, marker);
}

/** Advance a directory slot cursor across a cluster boundary.
 * @param directory Parent directory inode.
 * @param cluster In/out cluster containing the current slot.
 * @param offset In/out byte offset within the cluster.
 * @return 0 on success, or -1 when no following cluster exists.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_advance_directory_slot(struct inode *directory,
                                        uint32_t *cluster, uint32_t *offset)
{
    struct fat32_volume *volume =
        (struct fat32_volume *)directory->sb->private_data;
    *offset += 32U;
    if (*offset == volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE) {
        uint32_t next;
        if (fat32_next_cluster(directory, *cluster, &next) != 0 || next == 0)
            return -1;
        *cluster = next;
        *offset = 0;
    }
    return 0;
}

/** Write a FAT long-name slot sequence and its short directory entry.
 * @param directory Parent directory inode.
 * @param name Validated long filename.
 * @param length Filename length.
 * @param mode VFS regular-file or directory type.
 * @param first_cluster First data cluster, or zero for a new file.
 * @param entry_cluster Receives short-entry cluster.
 * @param entry_offset Receives short-entry cluster-relative offset.
 * @return 0 on success, or -1 on allocation or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_write_new_directory_entry(
    struct inode *directory, const char *name, uint32_t length, uint32_t mode,
    uint32_t first_cluster, uint32_t *entry_cluster, uint16_t *entry_offset)
{
    uint8_t short_name[11];
    uint8_t checksum;
    uint32_t long_slots = (length + 12U) / 13U;
    uint32_t cluster, offset;
    uint16_t first_offset;
    int append_only;

    if (fat32_make_short_alias(directory, name, short_name) != 0)
        return -1;
    checksum = fat32_lfn_checksum(short_name);
    if (fat32_find_free_slots(directory, long_slots + 1U, &cluster,
                              &first_offset, &append_only) != 0)
        return -1;
    offset = first_offset;

    for (uint32_t slot = 0; slot < long_slots; ++slot) {
        uint8_t entry[32] = {0};
        uint32_t sequence = long_slots - slot;
        uint32_t base = (sequence - 1U) * 13U;
        entry[0] = (uint8_t)sequence;
        if (sequence == long_slots)
            entry[0] |= 0x40U;
        entry[11] = 0x0FU;
        entry[13] = checksum;
        for (uint32_t i = 0; i < 13; ++i) {
            uint32_t position = base + i;
            uint16_t code = position < length ? (uint8_t)name[position] :
                            position == length ? 0 : 0xFFFFU;
            static const uint8_t name_offsets[13] = {
                1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
            };
            entry[name_offsets[i]] = (uint8_t)code;
            entry[name_offsets[i] + 1U] = (uint8_t)(code >> 8);
        }
        if (fat32_write_directory_slot(directory, cluster, offset, entry) != 0)
            return -1;
        if (fat32_advance_directory_slot(directory, &cluster, &offset) != 0)
            return -1;
    }

    uint8_t entry[32] = {0};
    for (uint32_t i = 0; i < 11; ++i)
        entry[i] = short_name[i];
    entry[11] = mode == VFS_MODE_DIRECTORY ? 0x10U : 0x20U;
    entry[16] = 0x21U;
    entry[18] = 0x21U;
    entry[24] = 0x21U;
    entry[20] = (uint8_t)(first_cluster >> 16);
    entry[21] = (uint8_t)(first_cluster >> 24);
    entry[26] = (uint8_t)first_cluster;
    entry[27] = (uint8_t)(first_cluster >> 8);
    if (append_only &&
        fat32_write_end_marker(directory, cluster, (uint16_t)offset) != 0)
        return -1;
    if (fat32_write_directory_slot(directory, cluster, offset, entry) != 0)
        return -1;
    *entry_cluster = cluster;
    *entry_offset = (uint16_t)offset;
    return 0;
}

/** Initialize a newly allocated FAT32 directory with dot entries.
 * @param parent Parent directory inode.
 * @param cluster New directory's first cluster.
 * @return 0 on success, or -1 on invalid cluster or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_initialize_directory(struct inode *parent, uint32_t cluster)
{
    struct fat32_volume *volume =
        (struct fat32_volume *)parent->sb->private_data;
    struct fat32_inode_data *parent_data =
        (struct fat32_inode_data *)parent->private_data;
    uint8_t sector[BLKDEV_SECTOR_SIZE] = {0};
    uint32_t first_sector;
    uint32_t parent_cluster = parent_data->first_cluster;

    if (fat32_cluster_sector(volume, cluster, &first_sector) != 0)
        return -1;
    sector[0] = '.';
    sector[11] = 0x10U;
    sector[20] = (uint8_t)(cluster >> 16);
    sector[21] = (uint8_t)(cluster >> 24);
    sector[26] = (uint8_t)cluster;
    sector[27] = (uint8_t)(cluster >> 8);

    sector[32] = '.';
    sector[33] = '.';
    for (uint32_t i = 34; i < 43; ++i)
        sector[i] = ' ';
    sector[32U + 11U] = 0x10U;
    sector[32U + 20U] = (uint8_t)(parent_cluster >> 16);
    sector[32U + 21U] = (uint8_t)(parent_cluster >> 24);
    sector[32U + 26U] = (uint8_t)parent_cluster;
    sector[32U + 27U] = (uint8_t)(parent_cluster >> 8);
    return blkdev_write(parent->sb->bdev, first_sector, sector);
}

/** Create a FAT32 regular file or directory within a parent directory.
 * @param directory Parent directory inode.
 * @param name New entry name.
 * @param mode VFS_MODE_REGULAR or VFS_MODE_DIRECTORY.
 * @param result Receives the new inode on success.
 * @return 0 on success, or -1 if the name exists or I/O/allocation fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_create_inode_entry(struct inode *directory, const char *name,
                             uint32_t mode, struct inode **result)
{
    uint32_t length, first_cluster = 0;
    uint32_t entry_cluster;
    uint16_t entry_offset;
    struct inode *inode;
    struct fat32_inode_data *data;

    if (directory == 0 || result == 0 ||
        (mode != VFS_MODE_REGULAR && mode != VFS_MODE_DIRECTORY) ||
        (directory->mode & VFS_MODE_DIRECTORY) == 0 ||
        fat32_validate_new_name(name, &length) != 0)
        return -1;
    *result = 0;

    struct inode *existing;
    if (fat32_lookup_inode(directory, name, &existing) == 0) {
        vfs_inode_release(existing);
        return -1;
    }
    if (mode == VFS_MODE_DIRECTORY &&
        fat32_allocate_cluster(directory->sb, &first_cluster) != 0)
        return -1;
    if (mode == VFS_MODE_DIRECTORY &&
        fat32_initialize_directory(directory, first_cluster) != 0) {
        fat32_set_cluster_value(directory->sb, first_cluster, 0);
        return -1;
    }

    inode = (struct inode *)calloc(1, sizeof(*inode));
    data = (struct fat32_inode_data *)calloc(1, sizeof(*data));
    if (inode == 0 || data == 0) {
        free(inode);
        free(data);
        if (first_cluster != 0)
            fat32_set_cluster_value(directory->sb, first_cluster, 0);
        return -1;
    }
    if (fat32_write_new_directory_entry(directory, name, length, mode,
            first_cluster, &entry_cluster, &entry_offset) != 0) {
        free(inode);
        free(data);
        if (first_cluster != 0)
            fat32_set_cluster_value(directory->sb, first_cluster, 0);
        return -1;
    }

    data->first_cluster = first_cluster;
    data->directory_cluster = entry_cluster;
    data->directory_offset = entry_offset;
    data->attributes = mode == VFS_MODE_DIRECTORY ? 0x10U : 0x20U;
    inode->ino = ((uint64_t)entry_cluster << 32) | entry_offset;
    inode->mode = mode;
    inode->sb = directory->sb;
    inode->ops = directory->ops;
    inode->private_data = data;

    *result = inode;
    return 0;
}