#include "fat32.h"

#include <lib/std/stdlib.h>

/** Decode a little-endian 16-bit field from an on-disk structure.
 * @param bytes Pointer to two bytes.
 * @return Decoded value.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static uint16_t fat32_le16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

/** Decode a little-endian 32-bit field from an on-disk structure.
 * @param bytes Pointer to four bytes.
 * @return Decoded value.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static uint32_t fat32_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/** Check whether a positive integer is a power of two.
 * @param value Candidate value.
 * @return Nonzero when value is a power of two.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_is_power_of_two(uint32_t value)
{
    return value != 0 && (value & (value - 1U)) == 0;
}

/** Allocate a VFS inode backed by a FAT directory record.
 * @param sb Owning mounted superblock.
 * @param ino Stable volume-relative inode number.
 * @param first_cluster First data cluster, or zero for an empty file.
 * @param size File length in bytes.
 * @param attributes FAT directory attributes.
 * @return Allocated inode, or NULL when allocation fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static struct inode *fat32_create_inode(struct superblock *sb, uint64_t ino,
                                        uint32_t first_cluster,
                                        uint32_t directory_cluster,
                                        uint16_t directory_offset,
                                        uint32_t size, uint8_t attributes);

extern const struct inode_ops fat32_inode_operations;
static int fat32_get_cluster_value(struct superblock *sb, uint32_t cluster,
                                   uint32_t *value);
static int fat32_invalidate_fsinfo(struct superblock *sb);
static void fat32_store_le32(uint8_t *bytes, uint32_t value);

/** Release resources owned by a mounted FAT32 superblock.
 * @param sb Superblock being unmounted.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static void fat32_unmount(struct superblock *sb)
{
    if (sb == 0)
        return;

    if (sb->root != 0) {
        free(sb->root->private_data);
        free(sb->root);
        sb->root = 0;
    }

    free(sb->private_data);
    sb->private_data = 0;
}

/** Mount and validate a FAT32 volume from a block device.
 * @param sb VFS superblock with its block device set.
 * @return 0 on success, or -1 for unsupported/corrupt media or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_mount(struct superblock *sb)
{
    uint8_t boot_sector[BLKDEV_SECTOR_SIZE];
    struct fat32_volume *volume;
    uint32_t bytes_per_sector, total_sectors, sectors_per_fat;
    uint32_t first_data_sector, cluster_count, root_cluster;
    uint32_t sectors_per_cluster, reserved_sectors, fat_count;
    uint16_t extended_flags;

    if (sb == 0 || sb->bdev == 0 ||
        blkdev_read(sb->bdev, 0, boot_sector) != 0 ||
        boot_sector[510] != 0x55 || boot_sector[511] != 0xAA)
        return -1;

    bytes_per_sector = fat32_le16(boot_sector + 11);
    sectors_per_cluster = boot_sector[13];
    reserved_sectors = fat32_le16(boot_sector + 14);
    fat_count = boot_sector[16];
    total_sectors = fat32_le16(boot_sector + 19);
    if (total_sectors == 0)
        total_sectors = fat32_le32(boot_sector + 32);
    sectors_per_fat = fat32_le16(boot_sector + 22);
    if (sectors_per_fat == 0)
        sectors_per_fat = fat32_le32(boot_sector + 36);
    root_cluster = fat32_le32(boot_sector + 44) & 0x0FFFFFFFU;
    extended_flags = fat32_le16(boot_sector + 40);

    if (bytes_per_sector != BLKDEV_SECTOR_SIZE ||
        fat32_le16(boot_sector + 17) != 0 ||
        fat32_le16(boot_sector + 22) != 0 ||
        fat32_le16(boot_sector + 42) != 0 ||
        !fat32_is_power_of_two(sectors_per_cluster) ||
        sectors_per_cluster > 128 || reserved_sectors == 0 ||
        fat_count == 0 || fat_count > 8 || sectors_per_fat == 0 ||
        total_sectors == 0 || total_sectors > sb->bdev->capacity_lba ||
        root_cluster < 2)
        return -1;

    if (reserved_sectors > total_sectors ||
        fat_count > (total_sectors - reserved_sectors) / sectors_per_fat)
        return -1;
    first_data_sector = reserved_sectors + fat_count * sectors_per_fat;
    if (first_data_sector >= total_sectors)
        return -1;

    cluster_count = (total_sectors - first_data_sector) /
                    sectors_per_cluster;
    if (cluster_count == 0 || cluster_count > 0x0FFFFFEEU ||
        root_cluster - 2U >= cluster_count ||
        (uint64_t)(cluster_count + 2U) * 4U >
            (uint64_t)sectors_per_fat * BLKDEV_SECTOR_SIZE)
        return -1;
    if ((extended_flags & 0x0080U) != 0 &&
        (extended_flags & 0x000FU) >= fat_count)
        return -1;

    volume = (struct fat32_volume *)calloc(1, sizeof(*volume));
    if (volume == 0)
        return -1;
    volume->sectors_per_cluster = sectors_per_cluster;
    volume->reserved_sectors = reserved_sectors;
    volume->fat_count = fat_count;
    volume->sectors_per_fat = sectors_per_fat;
    volume->total_sectors = total_sectors;
    volume->first_data_sector = first_data_sector;
    volume->cluster_count = cluster_count;
    volume->root_cluster = root_cluster;
    volume->next_free_hint = 2;
    volume->fsinfo_sector = fat32_le16(boot_sector + 48);
    if (volume->fsinfo_sector >= reserved_sectors)
        volume->fsinfo_sector = 0xFFFFFFFFU;
    volume->backup_boot_sector = fat32_le16(boot_sector + 50);
    if (volume->backup_boot_sector >= reserved_sectors)
        volume->backup_boot_sector = 0xFFFFFFFFU;
    volume->fat_mirroring = (extended_flags & 0x0080U) == 0;
    volume->active_fat = volume->fat_mirroring ? 0 : extended_flags & 0x000FU;
    sb->private_data = volume;

    sb->root = fat32_create_inode(sb, root_cluster, root_cluster, 0, 0, 0,
                                  0x10U);
    if (sb->root == 0) {
        fat32_unmount(sb);
        return -1;
    }
    return 0;
}

/** Register FAT32 with the VFS filesystem registry.
 * @return 0 on success, or -1 if registration fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_register(void)
{
    extern const struct filesystem_type fat32_filesystem_type;
    return vfs_register_filesystem(&fat32_filesystem_type);
}

const struct filesystem_type fat32_filesystem_type = {
    .name = "fat32",
    .mount = fat32_mount,
    .unmount = fat32_unmount
};

/** Translate a data cluster to its first partition-relative sector.
 * @param volume Mounted FAT32 volume.
 * @param cluster Data cluster number.
 * @param first_sector Receives the first sector of the cluster.
 * @return 0 on success, or -1 for an invalid cluster.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_cluster_sector(const struct fat32_volume *volume, uint32_t cluster,
                         uint32_t *first_sector)
{
    uint64_t sector;

    if (volume == 0 || first_sector == 0 || cluster < 2 ||
        cluster - 2U >= volume->cluster_count)
        return -1;

    sector = (uint64_t)volume->first_data_sector +
             (uint64_t)(cluster - 2U) * volume->sectors_per_cluster;
    if (sector >= volume->total_sectors ||
        volume->sectors_per_cluster > volume->total_sectors - sector)
        return -1;
    *first_sector = (uint32_t)sector;
    return 0;
}

/** Read the next cluster from the first FAT copy.
 * @param inode Any inode from the mounted volume.
 * @param cluster Current data cluster.
 * @param next Receives the next cluster, or zero at end of chain.
 * @return 0 on success, or -1 for invalid/corrupt FAT data or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_next_cluster(const struct inode *inode, uint32_t cluster,
                       uint32_t *next)
{
    struct fat32_volume *volume;
    uint32_t value;

    if (inode == 0 || inode->sb == 0 || inode->sb->private_data == 0 ||
        next == 0)
        return -1;
    volume = (struct fat32_volume *)inode->sb->private_data;
    if (cluster < 2 || cluster - 2U >= volume->cluster_count)
        return -1;

    if (fat32_get_cluster_value(inode->sb, cluster, &value) != 0)
        return -1;

    if (value >= 0x0FFFFFF8U) {
        *next = 0;
        return 0;
    }
    if (value < 2 || value == 0x0FFFFFF7U ||
        value - 2U >= volume->cluster_count)
        return -1;

    *next = value;
    return 0;
}

/** Read the raw 28-bit value of a FAT entry.
 * @param sb Mounted volume superblock.
 * @param cluster Cluster whose FAT entry is read.
 * @param value Receives the FAT entry.
 * @return 0 on success, or -1 on invalid cluster or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_get_cluster_value(struct superblock *sb, uint32_t cluster,
                                   uint32_t *value)
{
    struct fat32_volume *volume;
    uint8_t sector[BLKDEV_SECTOR_SIZE];
    uint32_t fat_index, fat_sector, byte_offset;

    if (sb == 0 || sb->bdev == 0 || sb->private_data == 0 || value == 0)
        return -1;
    volume = (struct fat32_volume *)sb->private_data;
    if (cluster < 2 || cluster - 2U >= volume->cluster_count)
        return -1;
    fat_index = volume->fat_mirroring ? 0 : volume->active_fat;
    byte_offset = cluster * 4U;
    fat_sector = volume->reserved_sectors +
                 fat_index * volume->sectors_per_fat +
                 byte_offset / BLKDEV_SECTOR_SIZE;
    if (byte_offset / BLKDEV_SECTOR_SIZE >= volume->sectors_per_fat ||
        blkdev_read(sb->bdev, fat_sector, sector) != 0)
        return -1;
    *value = fat32_le32(sector + byte_offset % BLKDEV_SECTOR_SIZE) &
             0x0FFFFFFFU;
    return 0;
}

/** Mark primary and backup FAT32 free-space hints as unknown.
 * The allocator scans the FAT itself, so stale FSInfo counters must not be
 * left advertised to other operating systems after a FAT mutation.
 * @param sb Mounted volume superblock.
 * @return 0 on success, or -1 on an FSInfo I/O error.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_invalidate_fsinfo(struct superblock *sb)
{
    struct fat32_volume *volume =
        (struct fat32_volume *)sb->private_data;
    uint32_t locations[2];
    uint32_t location_count = 0;

    if (volume->fsinfo_sector == 0xFFFFFFFFU)
        return 0;
    locations[location_count++] = volume->fsinfo_sector;
    if (volume->backup_boot_sector != 0xFFFFFFFFU) {
        uint32_t backup_fsinfo =
            volume->backup_boot_sector + volume->fsinfo_sector;
        if (backup_fsinfo < volume->reserved_sectors &&
            backup_fsinfo != volume->fsinfo_sector)
            locations[location_count++] = backup_fsinfo;
    }

    for (uint32_t i = 0; i < location_count; ++i) {
        uint8_t sector[BLKDEV_SECTOR_SIZE];
        uint32_t lba = locations[i];
        if (blkdev_read(sb->bdev, lba, sector) != 0)
            return -1;
        if (fat32_le32(sector) != 0x41615252U ||
            fat32_le32(sector + 484) != 0x61417272U ||
            fat32_le32(sector + 508) != 0xAA550000U)
            continue;
        fat32_store_le32(sector + 488, 0xFFFFFFFFU);
        fat32_store_le32(sector + 492, 0xFFFFFFFFU);
        if (blkdev_write(sb->bdev, lba, sector) != 0)
            return -1;
    }
    return 0;
}

/** Set a FAT cluster entry in the active FAT copy/copies.
 * @param sb Mounted volume superblock.
 * @param cluster Cluster whose FAT entry is updated.
 * @param value New 28-bit FAT entry value.
 * @return 0 on success, or -1 on invalid cluster or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_set_cluster_value(struct superblock *sb, uint32_t cluster,
                            uint32_t value)
{
    struct fat32_volume *volume;
    uint32_t byte_offset;
    uint8_t sector[BLKDEV_SECTOR_SIZE];

    if (sb == 0 || sb->bdev == 0 || sb->private_data == 0)
        return -1;
    volume = (struct fat32_volume *)sb->private_data;
    if (cluster < 2 || cluster - 2U >= volume->cluster_count)
        return -1;
    if (fat32_invalidate_fsinfo(sb) != 0)
        return -1;
    byte_offset = cluster * 4U;

    uint32_t copies = volume->fat_mirroring ? volume->fat_count : 1U;
    for (uint32_t copy = 0; copy < copies; ++copy) {
        uint32_t fat_index = volume->fat_mirroring ? copy : volume->active_fat;
        uint32_t fat_sector = volume->reserved_sectors +
                              fat_index * volume->sectors_per_fat +
                              byte_offset / BLKDEV_SECTOR_SIZE;
        uint32_t offset = byte_offset % BLKDEV_SECTOR_SIZE;
        uint32_t existing;

        if (byte_offset / BLKDEV_SECTOR_SIZE >= volume->sectors_per_fat ||
            blkdev_read(sb->bdev, fat_sector, sector) != 0)
            return -1;
        existing = fat32_le32(sector + offset) & 0xF0000000U;
        uint32_t updated = existing | (value & 0x0FFFFFFFU);
        for (uint32_t i = 0; i < 4; ++i)
            sector[offset + i] = (uint8_t)(updated >> (i * 8U));
        if (blkdev_write(sb->bdev, fat_sector, sector) != 0)
            return -1;
    }
    return 0;
}

/** Allocate and zero one free data cluster.
 * @param sb Mounted volume superblock.
 * @param cluster Receives the allocated cluster number.
 * @return 0 on success, or -1 when full or I/O fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_allocate_cluster(struct superblock *sb, uint32_t *cluster)
{
    struct fat32_volume *volume;
    uint8_t zero_sector[BLKDEV_SECTOR_SIZE] = {0};
    uint32_t start;

    if (sb == 0 || sb->private_data == 0 || cluster == 0)
        return -1;
    volume = (struct fat32_volume *)sb->private_data;
    start = volume->next_free_hint;
    if (start < 2 || start - 2U >= volume->cluster_count)
        start = 2;

    for (uint32_t i = 0; i < volume->cluster_count; ++i) {
        uint32_t candidate = 2U + ((start - 2U + i) % volume->cluster_count);
        uint32_t value;
        if (fat32_get_cluster_value(sb, candidate, &value) != 0)
            return -1;
        if (value != 0)
            continue;
        if (fat32_set_cluster_value(sb, candidate, 0x0FFFFFFFU) != 0)
            return -1;

        uint32_t first_sector;
        if (fat32_cluster_sector(volume, candidate, &first_sector) != 0) {
            fat32_set_cluster_value(sb, candidate, 0);
            return -1;
        }
        for (uint32_t sector = 0; sector < volume->sectors_per_cluster;
             ++sector) {
            if (blkdev_write(sb->bdev, first_sector + sector,
                             zero_sector) != 0) {
                fat32_set_cluster_value(sb, candidate, 0);
                return -1;
            }
        }
        volume->next_free_hint = candidate + 1U;
        if (volume->next_free_hint - 2U >= volume->cluster_count)
            volume->next_free_hint = 2;
        *cluster = candidate;
        return 0;
    }
    return -1;
}

/** Update the on-disk short directory entry for a file inode.
 * @param inode File or directory inode to persist.
 * @return 0 on success, or -1 for root inode or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_update_inode_record(struct inode *inode)
{
    struct fat32_inode_data *data;
    struct fat32_volume *volume;
    uint8_t sector[BLKDEV_SECTOR_SIZE];
    uint32_t first_sector;
    uint32_t sector_index, entry_offset;

    if (inode == 0 || inode->sb == 0 || inode->sb->private_data == 0 ||
        inode->private_data == 0)
        return -1;
    data = (struct fat32_inode_data *)inode->private_data;
    volume = (struct fat32_volume *)inode->sb->private_data;
    if (inode->size > 0xFFFFFFFFU || data->directory_cluster < 2 ||
        data->directory_offset + 32U >
            volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE ||
        fat32_cluster_sector(volume, data->directory_cluster,
                             &first_sector) != 0)
        return -1;

    sector_index = data->directory_offset / BLKDEV_SECTOR_SIZE;
    entry_offset = data->directory_offset % BLKDEV_SECTOR_SIZE;
    if (blkdev_read(inode->sb->bdev, first_sector + sector_index, sector) != 0)
        return -1;

    uint32_t cluster = data->first_cluster;
    uint32_t file_size = (uint32_t)inode->size;
    for (uint32_t i = 0; i < 2; ++i)
        sector[entry_offset + 20U + i] = (uint8_t)(cluster >> (16U + i * 8U));
    for (uint32_t i = 0; i < 2; ++i)
        sector[entry_offset + 26U + i] = (uint8_t)(cluster >> (i * 8U));
    for (uint32_t i = 0; i < 4; ++i)
        sector[entry_offset + 28U + i] = (uint8_t)(file_size >> (i * 8U));
    return blkdev_write(inode->sb->bdev, first_sector + sector_index, sector);
}

/** Allocate a VFS inode backed by a FAT directory record.
 * @param sb Owning mounted superblock.
 * @param ino Stable volume-relative inode number.
 * @param first_cluster First data cluster, or zero for an empty file.
 * @param size File length in bytes.
 * @param attributes FAT directory attributes.
 * @return Allocated inode, or NULL when allocation fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static struct inode *fat32_create_inode(struct superblock *sb, uint64_t ino,
                                        uint32_t first_cluster,
                                        uint32_t directory_cluster,
                                        uint16_t directory_offset,
                                        uint32_t size, uint8_t attributes)
{
    struct inode *inode = (struct inode *)calloc(1, sizeof(*inode));
    struct fat32_inode_data *data;

    if (inode == 0)
        return 0;
    data = (struct fat32_inode_data *)calloc(1, sizeof(*data));
    if (data == 0) {
        free(inode);
        return 0;
    }

    data->first_cluster = first_cluster;
    data->directory_cluster = directory_cluster;
    data->directory_offset = directory_offset;
    data->attributes = attributes;
    inode->ino = ino;
    inode->size = size;
    inode->mode = (attributes & 0x10U) != 0 ?
                  VFS_MODE_DIRECTORY : VFS_MODE_REGULAR;
    inode->sb = sb;
    inode->ops = &fat32_inode_operations;
    inode->private_data = data;
    return inode;
}

/** Release a FAT32 inode allocated for a directory lookup.
 * @param inode Inode to destroy.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static void fat32_release_inode(struct inode *inode)
{
    if (inode == 0)
        return;
    free(inode->private_data);
    free(inode);
}

/** Refresh inode size, attributes, and first cluster from its directory entry.
 * @param inode Inode to refresh.
 * @return 0 on success, or -1 if the entry is invalid or I/O fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_refresh_inode(struct inode *inode)
{
    struct fat32_inode_data *data;
    struct fat32_volume *volume;
    uint8_t sector[BLKDEV_SECTOR_SIZE];
    uint32_t first_sector, sector_index, entry_offset;
    uint32_t cluster;

    if (inode == 0 || inode->sb == 0 || inode->sb->private_data == 0 ||
        inode->private_data == 0)
        return -1;
    data = (struct fat32_inode_data *)inode->private_data;
    if (data->directory_cluster == 0)
        return 0;
    volume = (struct fat32_volume *)inode->sb->private_data;
    if (data->directory_offset + 32U >
            volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE ||
        fat32_cluster_sector(volume, data->directory_cluster,
                             &first_sector) != 0)
        return -1;
    sector_index = data->directory_offset / BLKDEV_SECTOR_SIZE;
    entry_offset = data->directory_offset % BLKDEV_SECTOR_SIZE;
    if (blkdev_read(inode->sb->bdev, first_sector + sector_index, sector) != 0 ||
        sector[entry_offset] == 0 || sector[entry_offset] == 0xE5U)
        return -1;

    cluster = ((uint32_t)fat32_le16(sector + entry_offset + 20U) << 16) |
              fat32_le16(sector + entry_offset + 26U);
    cluster &= 0x0FFFFFFFU;
    if (cluster != 0 &&
        (cluster < 2 || cluster - 2U >= volume->cluster_count))
        return -1;
    data->first_cluster = cluster;
    data->attributes = sector[entry_offset + 11U];
    inode->size = fat32_le32(sector + entry_offset + 28U);
    inode->mode = (data->attributes & 0x10U) != 0 ?
                  VFS_MODE_DIRECTORY : VFS_MODE_REGULAR;
    return 0;
}

extern int fat32_lookup_inode(struct inode *directory, const char *name,
                              struct inode **result);
extern int fat32_readdir_inode(struct inode *directory, uint64_t *cursor,
                               struct vfs_dirent *entry);
extern int fat32_read_inode(struct inode *inode, uint64_t offset,
                            void *buffer, uint32_t count);
extern int fat32_write_inode(struct inode *inode, uint64_t offset,
                             const void *buffer, uint32_t count);
extern int fat32_truncate_inode(struct inode *inode, uint64_t size);
extern int fat32_create_inode_entry(struct inode *directory, const char *name,
                                    uint32_t mode, struct inode **result);

const struct inode_ops fat32_inode_operations = {
    .lookup = fat32_lookup_inode,
    .read = fat32_read_inode,
    .write = fat32_write_inode,
    .create = fat32_create_inode_entry,
    .truncate = fat32_truncate_inode,
    .refresh = fat32_refresh_inode,
    .readdir = fat32_readdir_inode,
    .release = fat32_release_inode
};

/** Store a little-endian 16-bit value in an on-disk buffer.
 * @param bytes Destination bytes.
 * @param value Value to encode.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static void fat32_store_le16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

/** Store a little-endian 32-bit value in an on-disk buffer.
 * @param bytes Destination bytes.
 * @param value Value to encode.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static void fat32_store_le32(uint8_t *bytes, uint32_t value)
{
    for (uint32_t i = 0; i < 4; ++i)
        bytes[i] = (uint8_t)(value >> (i * 8U));
}

/** Check a whole disk for partition metadata before raw-volume formatting.
 * @param bdev Candidate whole disk.
 * @return 0 when no table is present, 1 when protected, or -1 on I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_check_no_partition_table(struct block_device *bdev)
{
    uint8_t sector[BLKDEV_SECTOR_SIZE];

    if (blkdev_is_partition_device(bdev))
        return 0;
    if (blkdev_read(bdev, 0, sector) != 0)
        return -1;
    if (sector[510] == 0x55 && sector[511] == 0xAA) {
        for (uint32_t i = 0; i < 4; ++i) {
            const uint8_t *entry = sector + 446U + i * 16U;
            if (entry[4] != 0 &&
                (fat32_le32(entry + 8) != 0 ||
                 fat32_le32(entry + 12) != 0))
                return 1;
        }
    }
    if (bdev->capacity_lba < 2 || blkdev_read(bdev, 1, sector) != 0)
        return -1;
    if (sector[0] == 'E' && sector[1] == 'F' && sector[2] == 'I' &&
        sector[3] == ' ' && sector[4] == 'P' && sector[5] == 'A' &&
        sector[6] == 'R' && sector[7] == 'T')
        return 1;
    if (blkdev_read(bdev, bdev->capacity_lba - 1U, sector) != 0)
        return -1;
    if (sector[0] == 'E' && sector[1] == 'F' && sector[2] == 'I' &&
        sector[3] == ' ' && sector[4] == 'P' && sector[5] == 'A' &&
        sector[6] == 'R' && sector[7] == 'T')
        return 1;
    return 0;
}

/** Format an explicitly selected block device or partition as FAT32.
 * Existing contents are overwritten; no partition table is created or changed.
 * @param bdev Registered block device/partition to format.
 * @return A FAT32_FORMAT_* result describing success or the failure reason.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_format(struct block_device *bdev)
{
    uint8_t boot[BLKDEV_SECTOR_SIZE] = {0};
    uint8_t sector[BLKDEV_SECTOR_SIZE];
    uint8_t fsinfo[BLKDEV_SECTOR_SIZE] = {0};
    uint32_t sectors_per_cluster = 1;
    uint32_t sectors_per_fat = 1;
    uint32_t cluster_count = 0;
    uint32_t first_data_sector = 0;
    uint32_t total_sectors;
    uint32_t fat_count = 2;
    const uint32_t reserved_sectors = 32;
    int partition_table;

    if (bdev == 0 || !blkdev_is_registered(bdev) || bdev->ops == 0 ||
        bdev->ops->write_sector == 0)
        return FAT32_FORMAT_INVALID_DEVICE;
    if (bdev->capacity_lba > 0xFFFFFFFFU)
        return FAT32_FORMAT_UNSUPPORTED;
    if (bdev->capacity_lba < FAT32_MIN_FORMAT_SECTORS)
        return FAT32_FORMAT_TOO_SMALL;
    if (vfs_is_device_mounted(bdev))
        return FAT32_FORMAT_DEVICE_MOUNTED;
    partition_table = fat32_check_no_partition_table(bdev);
    if (partition_table > 0)
        return FAT32_FORMAT_PARTITION_TABLE_PRESENT;
    if (partition_table < 0)
        return FAT32_FORMAT_IO_ERROR;
    total_sectors = (uint32_t)bdev->capacity_lba;

    for (;;) {
        sectors_per_fat = 1;
        int converged = 0;
        for (uint32_t iteration = 0; iteration < 32; ++iteration) {
            uint64_t overhead = reserved_sectors +
                                (uint64_t)fat_count * sectors_per_fat;
            if (overhead >= total_sectors)
                return FAT32_FORMAT_TOO_SMALL;
            cluster_count = (uint32_t)((total_sectors - overhead) /
                                       sectors_per_cluster);
            uint64_t fat_bytes = (uint64_t)(cluster_count + 2U) * 4U;
            uint32_t required_fat_sectors =
                (uint32_t)((fat_bytes + BLKDEV_SECTOR_SIZE - 1U) /
                           BLKDEV_SECTOR_SIZE);
            if (required_fat_sectors == sectors_per_fat) {
                converged = 1;
                first_data_sector = (uint32_t)overhead;
                break;
            }
            sectors_per_fat = required_fat_sectors;
        }
        if (!converged)
            return FAT32_FORMAT_UNSUPPORTED;
        if (cluster_count >= 65525U && cluster_count <= 0x0FFFFFEEU)
            break;
        if (cluster_count > 0x0FFFFFEEU && sectors_per_cluster < 128U)
            sectors_per_cluster *= 2U;
        else
            return cluster_count < 65525U ? FAT32_FORMAT_TOO_SMALL :
                                            FAT32_FORMAT_UNSUPPORTED;
    }

    for (uint32_t i = 0; i < BLKDEV_SECTOR_SIZE; ++i)
        sector[i] = 0;
    if (blkdev_write(bdev, 0, sector) != 0)
        return FAT32_FORMAT_IO_ERROR;

    for (uint32_t copy = 0; copy < fat_count; ++copy) {
        uint32_t fat_start = reserved_sectors + copy * sectors_per_fat;
        for (uint32_t index = 0; index < sectors_per_fat; ++index) {
            for (uint32_t i = 0; i < BLKDEV_SECTOR_SIZE; ++i)
                sector[i] = 0;
            if (index == 0) {
                fat32_store_le32(sector, 0x0FFFFFF8U);
                fat32_store_le32(sector + 4, 0xFFFFFFFFU);
                fat32_store_le32(sector + 8, 0x0FFFFFFFU);
            }
            if (blkdev_write(bdev, fat_start + index, sector) != 0)
                return FAT32_FORMAT_IO_ERROR;
        }
    }

    for (uint32_t i = 0; i < BLKDEV_SECTOR_SIZE; ++i)
        sector[i] = 0;
    for (uint32_t i = 0; i < sectors_per_cluster; ++i)
        if (blkdev_write(bdev, first_data_sector + i, sector) != 0)
            return FAT32_FORMAT_IO_ERROR;

    boot[0] = 0xEB;
    boot[1] = 0x58;
    boot[2] = 0x90;
    boot[3] = 'T'; boot[4] = 'I'; boot[5] = 'N'; boot[6] = 'O';
    boot[7] = 'S'; boot[8] = ' '; boot[9] = ' ';
    fat32_store_le16(boot + 11, BLKDEV_SECTOR_SIZE);
    boot[13] = (uint8_t)sectors_per_cluster;
    fat32_store_le16(boot + 14, reserved_sectors);
    boot[16] = (uint8_t)fat_count;
    boot[21] = 0xF8;
    fat32_store_le32(boot + 32, total_sectors);
    fat32_store_le32(boot + 36, sectors_per_fat);
    fat32_store_le16(boot + 40, 0);
    fat32_store_le16(boot + 42, 0);
    fat32_store_le32(boot + 44, 2);
    fat32_store_le16(boot + 48, 1);
    fat32_store_le16(boot + 50, 6);
    boot[64] = 0x80;
    boot[66] = 0x29;
    fat32_store_le32(boot + 67, 0x54494E4FU);
    for (uint32_t i = 0; i < 11; ++i)
        boot[71 + i] = i < 5 ? (uint8_t)"TINOS"[i] : ' ';
    const char fs_type[8] = {'F', 'A', 'T', '3', '2', ' ', ' ', ' '};
    for (uint32_t i = 0; i < 8; ++i)
        boot[82 + i] = (uint8_t)fs_type[i];
    boot[510] = 0x55;
    boot[511] = 0xAA;

    fat32_store_le32(fsinfo, 0x41615252U);
    fat32_store_le32(fsinfo + 484, 0x61417272U);
    fat32_store_le32(fsinfo + 488, 0xFFFFFFFFU);
    fat32_store_le32(fsinfo + 492, 0xFFFFFFFFU);
    fat32_store_le32(fsinfo + 508, 0xAA550000U);

    if (blkdev_write(bdev, 6, boot) != 0 ||
        blkdev_write(bdev, 7, fsinfo) != 0 ||
        blkdev_write(bdev, 1, fsinfo) != 0 ||
        blkdev_write(bdev, 0, boot) != 0)
        return FAT32_FORMAT_IO_ERROR;
    return FAT32_FORMAT_SUCCESS;
}