#ifndef FAT32_H
#define FAT32_H

#include "../vfs.h"

#define FAT32_MAX_LFN_ENTRIES 20U
/* Minimum 512-byte sectors for 65,525 clusters, one sector per cluster,
 * 32 reserved sectors, and two 512-sector FAT copies. */
#define FAT32_MIN_FORMAT_SECTORS 66581ULL

enum fat32_format_result {
    FAT32_FORMAT_SUCCESS = 0,
    FAT32_FORMAT_INVALID_DEVICE = -1,
    FAT32_FORMAT_TOO_SMALL = -2,
    FAT32_FORMAT_DEVICE_MOUNTED = -3,
    FAT32_FORMAT_PARTITION_TABLE_PRESENT = -4,
    FAT32_FORMAT_IO_ERROR = -5,
    FAT32_FORMAT_UNSUPPORTED = -6
};

struct fat32_volume {
    uint32_t sectors_per_cluster;
    uint32_t reserved_sectors;
    uint32_t fat_count;
    uint32_t sectors_per_fat;
    uint32_t total_sectors;
    uint32_t first_data_sector;
    uint32_t cluster_count;
    uint32_t root_cluster;
    uint32_t next_free_hint;
    uint32_t active_fat;
    uint32_t fsinfo_sector;
    uint32_t backup_boot_sector;
    uint8_t fat_mirroring;
};

struct fat32_inode_data {
    uint32_t first_cluster;
    uint32_t directory_cluster;
    uint16_t directory_offset;
    uint8_t attributes;
};

struct fat32_dir_record {
    char name[VFS_NAME_MAX + 1U];
    uint64_t ino;
    uint32_t first_cluster;
    uint32_t directory_cluster;
    uint16_t directory_offset;
    uint32_t size;
    uint8_t attributes;
};

extern const struct filesystem_type fat32_filesystem_type;

/** Register FAT32 with the VFS filesystem registry.
 * @return 0 on success, or -1 if registration fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_register(void);

/** Translate a data cluster to its first partition-relative sector.
 * @param volume Mounted FAT32 volume.
 * @param cluster Data cluster number.
 * @param first_sector Receives the first sector of the cluster.
 * @return 0 on success, or -1 for an invalid cluster.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_cluster_sector(const struct fat32_volume *volume, uint32_t cluster,
                         uint32_t *first_sector);

/** Read the next cluster from the first FAT copy.
 * @param inode Any inode from the mounted volume.
 * @param cluster Current data cluster.
 * @param next Receives the next cluster, or zero at end of chain.
 * @return 0 on success, or -1 for invalid/corrupt FAT data or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_next_cluster(const struct inode *inode, uint32_t cluster,
                       uint32_t *next);

/** Set a FAT cluster entry in the active FAT copy/copies.
 * @param sb Mounted volume superblock.
 * @param cluster Cluster whose FAT entry is updated.
 * @param value New 28-bit FAT entry value.
 * @return 0 on success, or -1 on invalid cluster or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_set_cluster_value(struct superblock *sb, uint32_t cluster,
                            uint32_t value);

/** Allocate and zero one free data cluster.
 * @param sb Mounted volume superblock.
 * @param cluster Receives the allocated cluster number.
 * @return 0 on success, or -1 when full or I/O fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_allocate_cluster(struct superblock *sb, uint32_t *cluster);

/** Update the on-disk short directory entry for a file inode.
 * @param inode File or directory inode to persist.
 * @return 0 on success, or -1 for root inode or I/O failure.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_update_inode_record(struct inode *inode);

/** Read the next visible directory record from a FAT32 directory.
 * Cursor is a visible-entry index; it advances only when an entry is returned.
 * @param directory Directory inode.
 * @param cursor Visible entry index and output next index.
 * @param record Receives the directory record.
 * @return 1 when an entry is returned, 0 at end, or -1 on I/O/corruption.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_read_directory_entry(struct inode *directory, uint64_t *cursor,
                               struct fat32_dir_record *record);

/** Format an explicitly selected block device or partition as FAT32.
 * Existing contents are overwritten; no partition table is created or changed.
 * @param bdev Registered block device/partition to format.
 * @return A FAT32_FORMAT_* result describing success or the failure reason.
 * @copyright See LICENSE.md.
 * @date 2026-12-12
 */
int fat32_format(struct block_device *bdev);

#endif