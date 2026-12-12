#include "fat32.h"

/** Ensure that a file has enough allocated clusters for an ending offset.
 * @param inode File inode.
 * @param ending_offset Exclusive byte end that must be addressable.
 * @return 0 on success, or -1 on allocation or FAT-chain failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_ensure_file_clusters(struct inode *inode,
                                      uint64_t ending_offset)
{
    struct fat32_inode_data *data =
        (struct fat32_inode_data *)inode->private_data;
    struct fat32_volume *volume =
        (struct fat32_volume *)inode->sb->private_data;
    uint64_t cluster_bytes =
        (uint64_t)volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE;
    uint64_t required = (ending_offset + cluster_bytes - 1U) / cluster_bytes;
    uint32_t current;

    if (required == 0)
        return 0;
    if (required > volume->cluster_count)
        return -1;
    if (data->first_cluster == 0) {
        if (fat32_allocate_cluster(inode->sb, &data->first_cluster) != 0)
            return -1;
        if (fat32_update_inode_record(inode) != 0) {
            fat32_set_cluster_value(inode->sb, data->first_cluster, 0);
            data->first_cluster = 0;
            return -1;
        }
    }

    current = data->first_cluster;
    uint64_t allocated = 1;
    for (uint32_t seen = 0; seen < volume->cluster_count; ++seen) {
        uint32_t next;
        if (allocated >= required)
            return 0;
        if (fat32_next_cluster(inode, current, &next) != 0)
            return -1;
        if (next == 0) {
            if (fat32_allocate_cluster(inode->sb, &next) != 0)
                return -1;
            if (fat32_set_cluster_value(inode->sb, current, next) != 0) {
                fat32_set_cluster_value(inode->sb, next, 0);
                return -1;
            }
        }
        current = next;
        ++allocated;
    }
    return -1;
}

/** Write a byte range to already allocated FAT32 file clusters.
 * @param inode File inode.
 * @param offset Starting byte position.
 * @param buffer Source bytes.
 * @param count Number of bytes to write.
 * @return 0 on success, or -1 on I/O or invalid-chain failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_write_bytes(struct inode *inode, uint64_t offset,
                             const uint8_t *buffer, uint32_t count)
{
    struct fat32_inode_data *data =
        (struct fat32_inode_data *)inode->private_data;
    struct fat32_volume *volume =
        (struct fat32_volume *)inode->sb->private_data;
    uint32_t cluster_bytes =
        volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE;
    uint32_t cluster = data->first_cluster;
    uint32_t copied = 0;
    uint64_t skip = offset / cluster_bytes;

    for (uint32_t seen = 0; seen < volume->cluster_count; ++seen) {
        if (skip == 0)
            break;
        if (fat32_next_cluster(inode, cluster, &cluster) != 0 || cluster == 0)
            return -1;
        --skip;
    }
    if (skip != 0)
        return -1;

    while (copied < count) {
        uint32_t first_sector;
        uint32_t within_cluster = (uint32_t)(offset % cluster_bytes);
        uint32_t sector_index = within_cluster / BLKDEV_SECTOR_SIZE;
        uint32_t sector_offset = within_cluster % BLKDEV_SECTOR_SIZE;
        if (fat32_cluster_sector(volume, cluster, &first_sector) != 0)
            return -1;

        while (copied < count &&
               sector_index < volume->sectors_per_cluster) {
            uint8_t sector[BLKDEV_SECTOR_SIZE];
            uint32_t amount = BLKDEV_SECTOR_SIZE - sector_offset;
            if (amount > count - copied)
                amount = count - copied;
            if (amount != BLKDEV_SECTOR_SIZE &&
                blkdev_read(inode->sb->bdev, first_sector + sector_index,
                            sector) != 0)
                return -1;
            for (uint32_t i = 0; i < amount; ++i)
                sector[sector_offset + i] = buffer[copied + i];
            if (blkdev_write(inode->sb->bdev, first_sector + sector_index,
                             sector) != 0)
                return -1;
            copied += amount;
            offset += amount;
            sector_offset = 0;
            ++sector_index;
        }
        if (copied == count)
            return 0;
        if (fat32_next_cluster(inode, cluster, &cluster) != 0 || cluster == 0)
            return -1;
    }
    return 0;
}

/** Read a byte range from a FAT32 file by following its cluster chain.
 * @param inode File inode.
 * @param offset Starting byte offset.
 * @param buffer Writable destination.
 * @param count Number of bytes requested.
 * @return Bytes read, or -1 for invalid cluster chains or block I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_read_inode(struct inode *inode, uint64_t offset, void *buffer,
                     uint32_t count)
{
    struct fat32_inode_data *data;
    struct fat32_volume *volume;
    uint8_t sector[BLKDEV_SECTOR_SIZE];
    uint8_t *destination = (uint8_t *)buffer;
    uint32_t cluster;
    uint32_t cluster_bytes;
    uint32_t copied = 0;
    uint64_t clusters_to_skip;

    if (inode == 0 || (count != 0 && buffer == 0) ||
        inode->sb == 0 || inode->sb->private_data == 0 ||
        inode->private_data == 0 ||
        (inode->mode & VFS_MODE_DIRECTORY) != 0)
        return -1;
    if (count == 0 || offset >= inode->size)
        return 0;
    if ((uint64_t)count > inode->size - offset)
        count = (uint32_t)(inode->size - offset);

    data = (struct fat32_inode_data *)inode->private_data;
    if (data->first_cluster < 2)
        return inode->size == 0 ? 0 : -1;
    volume = (struct fat32_volume *)inode->sb->private_data;
    cluster = data->first_cluster;
    cluster_bytes = volume->sectors_per_cluster * BLKDEV_SECTOR_SIZE;
    clusters_to_skip = offset / cluster_bytes;

    for (uint32_t seen = 0; seen < volume->cluster_count; ++seen) {
        uint32_t next;
        if (fat32_cluster_sector(volume, cluster, &next) != 0)
            return -1;

        if (clusters_to_skip != 0) {
            if (fat32_next_cluster(inode, cluster, &cluster) != 0 ||
                cluster == 0)
                return -1;
            --clusters_to_skip;
            continue;
        }

        uint32_t first_sector = next;
        uint32_t within_cluster = (uint32_t)(offset % cluster_bytes);
        uint32_t sector_index = within_cluster / BLKDEV_SECTOR_SIZE;
        uint32_t sector_offset = within_cluster % BLKDEV_SECTOR_SIZE;

        while (copied < count && sector_index < volume->sectors_per_cluster) {
            uint32_t amount = BLKDEV_SECTOR_SIZE - sector_offset;
            if (amount > count - copied)
                amount = count - copied;
            if (blkdev_read(inode->sb->bdev, first_sector + sector_index,
                            sector) != 0)
                return -1;
            for (uint32_t i = 0; i < amount; ++i)
                destination[copied + i] = sector[sector_offset + i];
            copied += amount;
            offset += amount;
            sector_offset = 0;
            ++sector_index;
        }
        if (copied == count)
            return (int)copied;

        if (fat32_next_cluster(inode, cluster, &cluster) != 0 ||
            cluster == 0)
            return -1;
    }
    return -1;
}

/** Write a byte range to a FAT32 file and persist its updated size.
 * @param inode File inode.
 * @param offset Starting byte offset.
 * @param buffer Source bytes.
 * @param count Number of bytes to write.
 * @return Bytes written, or -1 on invalid input, allocation, or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_write_inode(struct inode *inode, uint64_t offset,
                      const void *buffer, uint32_t count)
{
    uint8_t zeroes[BLKDEV_SECTOR_SIZE] = {0};
    uint64_t ending_offset;
    uint64_t old_size;
    uint32_t zero_count;

    if (inode == 0 || (count != 0 && buffer == 0) ||
        inode->sb == 0 || inode->sb->private_data == 0 ||
        inode->private_data == 0 ||
        (inode->mode & VFS_MODE_DIRECTORY) != 0)
        return -1;
    if (count == 0)
        return 0;
    if (offset > 0xFFFFFFFFU || count > 0xFFFFFFFFU - offset)
        return -1;

    ending_offset = offset + count;
    if (fat32_ensure_file_clusters(inode, ending_offset) != 0)
        return -1;

    old_size = inode->size;
    while (old_size < offset) {
        zero_count = (uint32_t)(offset - old_size);
        if (zero_count > sizeof(zeroes))
            zero_count = sizeof(zeroes);
        if (fat32_write_bytes(inode, old_size, zeroes, zero_count) != 0)
            return -1;
        old_size += zero_count;
    }

    if (fat32_write_bytes(inode, offset, (const uint8_t *)buffer, count) != 0)
        return -1;

    old_size = inode->size;
    if (ending_offset > old_size)
        inode->size = ending_offset;
    if (fat32_update_inode_record(inode) != 0) {
        inode->size = old_size;
        return -1;
    }
    return (int)count;
}

/** Free a complete FAT32 cluster chain.
 * @param inode File inode whose superblock owns the chain.
 * @param cluster First cluster in the chain, or zero.
 * @return 0 on success, or -1 on invalid chain or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
static int fat32_free_chain(struct inode *inode, uint32_t cluster)
{
    struct fat32_volume *volume =
        (struct fat32_volume *)inode->sb->private_data;

    for (uint32_t seen = 0; cluster != 0 && seen < volume->cluster_count;
         ++seen) {
        uint32_t next;
        if (fat32_next_cluster(inode, cluster, &next) != 0 ||
            fat32_set_cluster_value(inode->sb, cluster, 0) != 0)
            return -1;
        cluster = next;
    }
    return cluster == 0 ? 0 : -1;
}

/** Truncate a FAT32 regular file to zero bytes.
 * @param inode File inode to truncate.
 * @param size Requested size; only zero is currently supported.
 * @return 0 on success, or -1 for unsupported size or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_truncate_inode(struct inode *inode, uint64_t size)
{
    struct fat32_inode_data *data;
    uint32_t previous_cluster;
    uint64_t previous_size;

    if (inode == 0 || size != 0 || inode->private_data == 0 ||
        (inode->mode & VFS_MODE_DIRECTORY) != 0)
        return -1;
    data = (struct fat32_inode_data *)inode->private_data;
    previous_cluster = data->first_cluster;
    previous_size = inode->size;
    data->first_cluster = 0;
    inode->size = 0;
    if (fat32_update_inode_record(inode) != 0) {
        data->first_cluster = previous_cluster;
        inode->size = previous_size;
        return -1;
    }
    return fat32_free_chain(inode, previous_cluster);
}