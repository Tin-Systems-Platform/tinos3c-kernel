#include "commands.h"

#include <hal/blkdev/blkdev.h>
#include <core/mm/pmm.h>
#include <fs/fat32/fat32.h>
#include <fs/vfs.h>
#include <lib/std/stdio.h>

static struct vfs_context console_vfs_context;
static int console_vfs_context_ready;

/** Parse one unsigned decimal token.
 *  @param text Token start.
 *  @param value Output value.
 *  @return Pointer after token, or NULL for malformed/overflowing input.
 *  @copyright See LICENSE.md.
 *  @date 2026-11-25
 **/
static const char *parse_decimal(const char *text, uint64_t *value) {
    uint64_t result = 0;

    if (text == 0 || value == 0 || *text < '0' || *text > '9') return 0;

    while (*text >= '0' && *text <= '9') {
        uint32_t digit = (uint32_t)(*text++ - '0');

        if (result > (~0ULL - digit) / 10) return 0;
        result = result * 10 + digit;
    }

    *value = result;

    return text;
}

/** Write a byte-pattern sector and read it back for a destructive disk test.
 * @param device_index Registered disk index.
 * @param lba Target sector.
 * @return None; reports invalid input or I/O/verification errors.
 * @copyright See LICENSE.md.
 * @date 2026-11-25
 **/
static void disk_write_test(uint64_t device_index, uint64_t lba) {
    struct block_device *device = device_index > UINT32_MAX ? 0 : blkdev_get((uint32_t)device_index);

    uint8_t written[BLKDEV_SECTOR_SIZE];
    uint8_t readback[BLKDEV_SECTOR_SIZE];

    if (device == 0 || lba >= device->capacity_lba) {
        printf("disktest: invalid device index or LBA\n");
        return;
    }

    for (uint32_t i = 0; i < BLKDEV_SECTOR_SIZE; ++i) written[i] = (uint8_t)i;
    printf("WARNING: disktest overwrites %s LBA %u.\n", device->name, lba);

    if (blkdev_write(device, lba, written) != 0) {
        printf("disktest: write failed\n");
        return;
    }

    if (blkdev_read(device, lba, readback) != 0) {
        printf("disktest: readback failed\n");
        return;
    }

    for (uint32_t i = 0; i < BLKDEV_SECTOR_SIZE; ++i) {
        if (readback[i] != written[i]) {
            printf("disktest: mismatch at byte %u (expected %02x, got %02x)\n", i, written[i], readback[i]);
            return;
        }
    }

    printf("disktest: wrote and verified 512 test bytes\n");
}

/** Print total, used, and free physical memory statistics.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
static void show_memory_info(void) {

    uint64_t free = pmm_get_free_pages();
    uint64_t total = pmm_get_total_pages();
    uint64_t used = total - free;

    uint64_t free_mb = (free * 4096) / (1024 * 1024);
    uint64_t total_mb = (total * 4096) / (1024 * 1024);
    uint64_t used_mb = (used * 4096) / (1024 * 1024);
    uint32_t usage_percent = (used * 100) / total;


     printf("  Total: ");
    printf("%u", total_mb);
    printf(" MiB (");
    printf("%u", total);
    printf(" pages)\n");
    printf("  Used:  ");
    printf("%u", used_mb);
    printf(" MiB (");
    printf("%u", used);
    printf(" pages)\n");
    printf("  Free:  ");
    printf("%u", free_mb);
    printf(" MiB (");
    printf("%u", free);
    printf(" pages)\n");
    printf("  Usage: ");
    printf("%u", usage_percent);
    printf("%%\n");
}

/** Print a sector capacity using MiB or GiB units.
 * @param sectors Sector count.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
static void print_disk_size(uint64_t sectors)
{
    const uint64_t sectors_per_gib = 2097152ULL;
    const uint64_t sectors_per_mib = 2048ULL;

    if (sectors >= sectors_per_gib) {
        uint64_t whole = sectors / sectors_per_gib;
        uint64_t fraction = (sectors % sectors_per_gib) * 100 / sectors_per_gib;

        printf("%u.", whole);
        if (fraction < 10) printf("0");
        printf("%u GiB", fraction);
    } else {
        uint64_t whole = sectors / sectors_per_mib;
        uint64_t fraction = (sectors % sectors_per_mib) * 100 / sectors_per_mib;

        printf("%u.", whole);
        if (fraction < 10) printf("0");
        printf("%u MiB", fraction);
    }
}

/** Parse a whitespace-separated command into a bounded token array.
 * @param command Mutable command line.
 * @param tokens Output token pointers.
 * @param capacity Maximum tokens available.
 * @return Token count, or zero when the token array is too small.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
static uint32_t split_command(char *command, char **tokens, uint32_t capacity)
{
    uint32_t count = 0;
    char *cursor = command;

    while (*cursor != 0) {
        while (*cursor == ' ' || *cursor == '\t') ++cursor;

        if (*cursor == 0) break;
        if (count == capacity) return 0;

        if (*cursor == '"' || *cursor == '\'') {
            char quote = *cursor++;
            tokens[count++] = cursor;
            while (*cursor != 0 && *cursor != quote) ++cursor;
            if (*cursor == 0)
                return 0;
            *cursor++ = 0;
            if (*cursor != 0 && *cursor != ' ' && *cursor != '\t')
                return 0;
        } else {
            tokens[count++] = cursor;
            while (*cursor != 0 && *cursor != ' ' && *cursor != '\t')
                ++cursor;
            if (*cursor != 0)
                *cursor++ = 0;
        }
    }
    return count;
}

/** Parse one complete unsigned decimal command token.
 * @param token Text token.
 * @param value Output value.
 * @return Nonzero if the token contains only a valid decimal integer.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
static int parse_number_token(const char *token, uint64_t *value)
{
    const char *end = parse_decimal(token, value);

    return end != 0 && *end == 0;
}

/** Ensure the console's per-caller VFS context is initialized.
 * @return 0 on success, or -1 if initialization fails.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static int ensure_console_vfs_context(void)
{
    if (console_vfs_context_ready)
        return 0;
    if (vfs_context_init(&console_vfs_context) != 0)
        return -1;
    console_vfs_context_ready = 1;
    return 0;
}

/** Join command tokens into a bounded text buffer with single spaces.
 * @param tokens Token array.
 * @param first First token to include.
 * @param count Total number of tokens.
 * @param buffer Destination buffer.
 * @param capacity Destination capacity including terminator.
 * @return 0 on success, or -1 if the result does not fit.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static int join_tokens(char **tokens, uint32_t first, uint32_t count,
                       char *buffer, uint32_t capacity)
{
    uint32_t length = 0;

    if (tokens == 0 || buffer == 0 || capacity == 0 || first > count)
        return -1;
    for (uint32_t token = first; token < count; ++token) {
        if (token != first) {
            if (length + 1U >= capacity)
                return -1;
            buffer[length++] = ' ';
        }
        for (const char *cursor = tokens[token]; *cursor != 0; ++cursor) {
            if (length + 1U >= capacity)
                return -1;
            buffer[length++] = *cursor;
        }
    }
    buffer[length] = 0;
    return 0;
}

/** List the block devices available to filesystem commands.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static void list_filesystem_devices(void)
{
    uint32_t count = 0;

    for (uint32_t index = 0; index < BLKDEV_MAX_DEVICES; ++index) {
        struct block_device *device = blkdev_get(index);
        if (device == 0)
            break;
        printf("%u: %s (%u sectors, %s)\n", index, device->name,
               device->capacity_lba,
               blkdev_is_partition_device(device) ? "partition" : "disk");
        ++count;
    }
    if (count == 0)
        printf("No block devices registered.\n");
}

/** Print a file as text through the VFS.
 * @param path File path.
 * @return None; reports open/read errors.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static void print_vfs_file(const char *path)
{
    struct file *file;
    uint8_t bytes[128];
    int amount;
    int last_character = '\n';

    if (vfs_open_at(&console_vfs_context, path, VFS_O_RDONLY, &file) != 0) {
        printf("cat: could not open %s\n", path);
        return;
    }
    while ((amount = vfs_read(file, bytes, sizeof(bytes))) > 0) {
        for (int i = 0; i < amount; ++i) {
            putchar(bytes[i]);
            last_character = bytes[i];
        }
    }
    if (amount < 0)
        printf("\ncat: read failed\n");
    else if (last_character != '\n')
        putchar('\n');
    vfs_close(file);
}

/** List a directory through the VFS.
 * @param path Directory path.
 * @return None; reports lookup and iteration errors.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static void list_vfs_directory(const char *path)
{
    struct file *directory;
    struct vfs_dirent entry;
    int status;

    if (vfs_open_at(&console_vfs_context, path, VFS_O_RDONLY, &directory) != 0) {
        printf("ls: could not open %s\n", path);
        return;
    }
    while ((status = vfs_readdir(directory, &entry)) == 1) {
        putchar((entry.type & VFS_MODE_DIRECTORY) != 0 ? 'd' : '-');
        printf(" %s\n", entry.name);
    }
    if (status < 0)
        printf("ls: directory read failed\n");
    vfs_close(directory);
}

/** Print a compact summary of the interactive console commands.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
void console_cmd_help(void)
{
    printf("Console commands:\n");
    printf("  help                         Show this help\n");
    printf("  pwd | cd <path>              Show/change working directory\n");
    printf("  ls [path] | cat <path>       List a directory or print a file\n");
    printf("  touch <path> | mkdir <path>  Create a file or directory\n");
    printf("  write <path> <text>          Replace file contents\n");
    printf("  append <path> <text>         Append text to a file\n");
    printf("  stat <path>                  Show file metadata\n");
    printf("  devices                      List disks and partitions\n");
    printf("  mount-root <device>          Mount FAT32 as root if no root is mounted\n");
    printf("  mount <device> <path>        Mount FAT32 at an existing directory\n");
    printf("  mkfs fat32 <device> confirm  Format the selected unmounted volume\n");
    printf("  format <device> confirm      Same FAT32 format operation\n");
    printf("  disk help | disktest <dev> <LBA>  Disk tools (disktest overwrites data)\n");
    printf("  massstorageinfo | meminfo | crash | halt | poweroff | exit\n");
    printf("Format erases a volume; whole disks with partition tables are protected.\n");
    printf("Use 'devices' to choose a partition index. Paths containing spaces may be quoted.\n");
}

/** Dispatch a VFS or device command entered at the console.
 * @param command Mutable, null-terminated command line.
 * @return None; reports command results to the console.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
void console_cmd_filesystem(char *command)
{
    char *tokens[64];
    uint32_t count;
    uint64_t number;

    if (command == 0)
        return;
    count = split_command(command, tokens, 64);
    if (count == 0) {
        printf("Invalid command syntax. Type 'help'.\n");
        return;
    }
    if (strcmp(tokens[0], "devices") == 0 && count == 1) {
        list_filesystem_devices();
        return;
    }
    if (strcmp(tokens[0], "mount-root") == 0 && count == 2 &&
        parse_number_token(tokens[1], &number) && number <= UINT32_MAX) {
        struct block_device *device = blkdev_get((uint32_t)number);
        if (device == 0 || vfs_mount_root(device, "fat32") != 0)
            printf("mount-root: failed; use a valid FAT32 device when no root is mounted.\n");
        else
            printf("Mounted %s as the VFS root.\n", device->name);
        return;
    }
    int format_command =
        strcmp(tokens[0], "mkfs") == 0 && count == 4 &&
        strcmp(tokens[1], "fat32") == 0 &&
        parse_number_token(tokens[2], &number) && number <= UINT32_MAX &&
        strcmp(tokens[3], "confirm") == 0;
    if (strcmp(tokens[0], "format") == 0 && count == 3 &&
        parse_number_token(tokens[1], &number) && number <= UINT32_MAX &&
        strcmp(tokens[2], "confirm") == 0)
        format_command = 1;
    if (format_command) {
        struct block_device *device = blkdev_get((uint32_t)number);
        int result = device == 0 ? FAT32_FORMAT_INVALID_DEVICE :
                                   fat32_format(device);
        if (result == FAT32_FORMAT_INVALID_DEVICE) {
            printf("%s: no device at that index; run 'devices'.\n", tokens[0]);
        } else if (result == FAT32_FORMAT_DEVICE_MOUNTED) {
            printf("%s: device is mounted; choose an unmounted volume.\n",
                   tokens[0]);
        } else if (result == FAT32_FORMAT_TOO_SMALL) {
            printf("%s: volume is too small; FAT32 needs at least %u sectors.\n",
                   tokens[0], FAT32_MIN_FORMAT_SECTORS);
        } else if (result == FAT32_FORMAT_PARTITION_TABLE_PRESENT) {
            printf("%s: this disk has a partition table; select a partition from 'devices'.\n",
                   tokens[0]);
        } else if (result == FAT32_FORMAT_UNSUPPORTED) {
            printf("%s: this device size or geometry is not supported.\n",
                   tokens[0]);
        } else if (result == FAT32_FORMAT_IO_ERROR) {
            printf("%s: device I/O failed while formatting.\n", tokens[0]);
        } else if (result != FAT32_FORMAT_SUCCESS) {
            printf("%s: formatting failed.\n", tokens[0]);
        } else {
            printf("Formatted %s as FAT32. Mount it with 'mount %u <path>'.\n",
                   device->name, number);
        }
        return;
    }
    if (strcmp(tokens[0], "mkfs") == 0 || strcmp(tokens[0], "format") == 0) {
        printf("Usage: mkfs fat32 <device-index> confirm, or format <device-index> confirm\n");
        return;
    }
    if (strcmp(tokens[0], "mount") == 0 && count == 3 &&
        parse_number_token(tokens[1], &number) && number <= UINT32_MAX) {
        struct block_device *device = blkdev_get((uint32_t)number);
        if (device == 0 || vfs_mount(device, "fat32", tokens[2]) != 0)
            printf("mount: failed; use a valid FAT32 device and an existing directory.\n");
        else
            printf("Mounted %s at %s.\n", device->name, tokens[2]);
        return;
    }
    if (ensure_console_vfs_context() != 0) {
        printf("Filesystem context is unavailable.\n");
        return;
    }
    if (strcmp(tokens[0], "pwd") == 0 && count == 1) {
        char path[VFS_PATH_MAX + 1U];
        if (vfs_getcwd(&console_vfs_context, path, sizeof(path)) == 0)
            printf("%s\n", path);
        else
            printf("pwd: could not read working directory\n");
        return;
    }
    if (strcmp(tokens[0], "cd") == 0 && count == 2) {
        if (vfs_chdir(&console_vfs_context, tokens[1]) != 0)
            printf("cd: not a directory: %s\n", tokens[1]);
        return;
    }
    if (strcmp(tokens[0], "ls") == 0 && count <= 2) {
        list_vfs_directory(count == 2 ? tokens[1] : ".");
        return;
    }
    if (strcmp(tokens[0], "cat") == 0 && count == 2) {
        print_vfs_file(tokens[1]);
        return;
    }
    if (strcmp(tokens[0], "mkdir") == 0 && count == 2) {
        if (vfs_mkdir_at(&console_vfs_context, tokens[1]) != 0)
            printf("mkdir: could not create %s\n", tokens[1]);
        return;
    }
    if (strcmp(tokens[0], "touch") == 0 && count == 2) {
        struct file *file;
        if (vfs_open_at(&console_vfs_context, tokens[1],
                        VFS_O_CREAT | VFS_O_WRONLY, &file) != 0)
            printf("touch: could not create/open %s\n", tokens[1]);
        else
            vfs_close(file);
        return;
    }
    if ((strcmp(tokens[0], "write") == 0 ||
         strcmp(tokens[0], "append") == 0) && count >= 2) {
        char text[128];
        struct file *file;
        int is_append = strcmp(tokens[0], "append") == 0;
        uint32_t text_length;
        if (join_tokens(tokens, 2, count, text, sizeof(text)) != 0) {
            printf("%s: text is too long\n", tokens[0]);
            return;
        }
        text_length = 0;
        while (text[text_length] != 0)
            ++text_length;
        int flags = VFS_O_CREAT | VFS_O_WRONLY |
                    (is_append ? VFS_O_APPEND : VFS_O_TRUNC);
        if (vfs_open_at(&console_vfs_context, tokens[1], flags, &file) != 0) {
            printf("%s: could not open %s\n", tokens[0], tokens[1]);
            return;
        }
        int written = vfs_write(file, text, text_length);
        if (written != (int)text_length)
            printf("%s: write failed\n", tokens[0]);
        vfs_close(file);
        return;
    }
    if (strcmp(tokens[0], "stat") == 0 && count == 2) {
        struct vfs_stat info;
        if (vfs_stat_at(&console_vfs_context, tokens[1], &info) != 0)
            printf("stat: could not find %s\n", tokens[1]);
        else
            printf("%s: %s, %u bytes, inode %u\n", tokens[1],
                   (info.mode & VFS_MODE_DIRECTORY) != 0 ?
                       "directory" : "file",
                   info.size, info.ino);
        return;
    }
    printf("Unknown or incomplete command. Type 'help'.\n");
}

/** Show a disk and all its current partition entries.
 * @param disk_index Zero-based whole-disk number.
 * @return None; prints an error if the disk does not exist.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
static void show_disk_info(uint64_t disk_index)
{
    struct block_device *disk = disk_index > UINT32_MAX ? 0 :
        blkdev_disk_get((uint32_t)disk_index);
    if (disk == 0) {
        printf("No disk with that number. Use 'disk list' to see available disks.\n");
        return;
    }

    enum blkdev_partition_table table = blkdev_disk_table(disk);
    const char *table_name = table == BLKDEV_PARTITION_TABLE_MBR ? "MBR" :
        table == BLKDEV_PARTITION_TABLE_GPT ? "GPT" : "not initialized";
    printf("Disk %u: %s, ", disk_index, disk->name);
    print_disk_size(disk->capacity_lba);
    printf(" (%u sectors), table: %s\n", disk->capacity_lba, table_name);

    if (table == BLKDEV_PARTITION_TABLE_NONE) {
        printf("  No supported partition table. Run 'disk help' for setup steps.\n");
        return;
    }

    uint32_t listed = 0;
    uint32_t max_entries = table == BLKDEV_PARTITION_TABLE_MBR ? 4 : 128;
    for (uint32_t number = 1; number <= max_entries; ++number) {
        struct blkdev_partition_info info;
        if (blkdev_partition_get_info(disk, number, &info) != 0) continue;
        printf("  %s: start LBA %u, ", info.name, info.start_lba);
        print_disk_size(info.sector_count);
        printf(" (%u sectors)\n", info.sector_count);
        ++listed;
    }
    if (listed == 0) printf("  No partitions yet. Use 'disk create' to add one.\n");
}

/** List disks or perform one beginner-oriented disk-management command.
 * Supported sizes are whole MiB; omitted create start means first available
 * aligned space. Initialization and deletion change table metadata.
 * @param command Mutable command line beginning with "disk".
 * @return None; prints usage and operation status.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
static void disk_command(char *command)
{
    char *tokens[6];
    uint32_t count = split_command(command, tokens, 6);
    uint64_t disk_index, value, size_lba, start_lba;
    struct block_device *disk;

    if (count < 2 || strcmp(tokens[1], "help") == 0) {
        printf("Disk commands (disk numbers start at 0):\n");
        printf("  disk list\n");
        printf("  disk info <disk>\n");
        printf("  disk init <disk> mbr|gpt  (use on a blank disk)\n");
        printf("  disk create <disk> <size-MiB> [start-MiB]\n");
        printf("  disk resize <disk> <partition> <new-size-MiB> [confirm-shrink]\n");
        printf("  disk delete <disk> <partition>  (removes entry; keeps data)\n");
        printf("Create chooses the first free 1 MiB-aligned space when start is omitted.\n");
        printf("Example: disk init 0 gpt, then disk create 0 1024, then disk list.\n");
        printf("Resize keeps the start; shrinking can cut off filesystem data.\n");
        printf("Delete removes the table entry, so filesystems on it become inaccessible.\n");
        return;
    }

    if (strcmp(tokens[1], "list") == 0) {
        uint32_t disk_count = blkdev_disk_count();
        if (disk_count == 0) printf("No disks registered.\n");
        for (uint32_t i = 0; i < disk_count; ++i) {
            show_disk_info(i);
        }
        return;
    }

    if (strcmp(tokens[1], "info") == 0 && count == 3 &&
        parse_number_token(tokens[2], &disk_index)) {
        show_disk_info(disk_index);
        return;
    }

    if (count < 3 || !parse_number_token(tokens[2], &disk_index) ||
        disk_index > UINT32_MAX || (disk = blkdev_disk_get((uint32_t)disk_index)) == 0) {
        printf("Invalid disk number. Use 'disk list' to see available disks.\n");
        return;
    }

    if (strcmp(tokens[1], "init") == 0 && count == 4) {
        enum blkdev_partition_table table = strcmp(tokens[3], "mbr") == 0 ?
            BLKDEV_PARTITION_TABLE_MBR : strcmp(tokens[3], "gpt") == 0 ?
            BLKDEV_PARTITION_TABLE_GPT : BLKDEV_PARTITION_TABLE_NONE;
        if (table == BLKDEV_PARTITION_TABLE_NONE) {
            printf("Choose 'mbr' or 'gpt'.\n");
        } else if (blkdev_disk_initialize(disk, table) != 0) {
            printf("Could not initialize disk. It may already contain a table or data.\n");
        } else {
            printf("Initialized %s with %s.\n", disk->name,
                   table == BLKDEV_PARTITION_TABLE_MBR ? "MBR" : "GPT");
        }
        return;
    }

    if (strcmp(tokens[1], "create") == 0 && (count == 4 || count == 5) &&
        parse_number_token(tokens[3], &value) && value != 0 &&
        value <= ~0ULL / 2048ULL) {
        size_lba = value * 2048ULL;
        start_lba = 0;
        if (count == 5) {
            if (!parse_number_token(tokens[4], &value) || value == 0 ||
                value > ~0ULL / 2048ULL) {
                printf("Start size must be a positive whole MiB.\n");
                return;
            }
            start_lba = value * 2048ULL;
        }
        uint32_t number;
        if (blkdev_partition_create(disk, size_lba, start_lba, &number) != 0)
            printf("Could not create partition: size may not fit or the table may be full.\n");
        else {
            printf("Created partition %u on %s: ", number, disk->name);
            print_disk_size(size_lba);
            printf(".\n");
        }
        return;
    }

    if (strcmp(tokens[1], "resize") == 0 && (count == 5 || count == 6) &&
        parse_number_token(tokens[3], &value) && value > 0 && value <= UINT32_MAX &&
        parse_number_token(tokens[4], &size_lba) && size_lba > 0 &&
        size_lba <= ~0ULL / 2048ULL) {
        struct blkdev_partition_info old_info;
        if (count == 6 && strcmp(tokens[5], "confirm-shrink") != 0) {
            printf("For a smaller size, add 'confirm-shrink' after the size.\n");
            return;
        }
        size_lba *= 2048ULL;
        if (blkdev_partition_get_info(disk, (uint32_t)value, &old_info) != 0) {
            printf("No partition with that number.\n");
            return;
        }
        if (size_lba < old_info.sector_count &&
            (count != 6 || strcmp(tokens[5], "confirm-shrink") != 0)) {
            printf("Shrinking can cut off filesystem data. Shrink the filesystem first, then repeat with 'confirm-shrink'.\n");
            return;
        }
        if (blkdev_partition_resize(disk, (uint32_t)value, size_lba) != 0)
            printf("Could not resize partition: it may overlap another partition or exceed the disk.\n");
        else printf("Resized partition %u.\n", value);
        return;
    }

    if (strcmp(tokens[1], "delete") == 0 && count == 4 &&
        parse_number_token(tokens[3], &value) && value > 0 && value <= UINT32_MAX) {
        if (blkdev_partition_delete(disk, (uint32_t)value) != 0)
            printf("Could not delete that partition.\n");
        else printf("Removed partition %u's table entry; its data sectors were not erased.\n", value);
        return;
    }

    printf("Unknown or incomplete disk command. Type 'disk help'.\n");
}

/** Display physical memory usage statistics.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
void console_cmd_meminfo(void)
{
    show_memory_info();
}

/** Handle the disk-management command and its arguments.
 * @param command Mutable, null-terminated line beginning with "disk".
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
void console_cmd_disk(char *command)
{
    if (command == 0) {
        return;
    }

    disk_command(command);
}

/** List registered block devices and their capacities.
 * @return None.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
void console_cmd_massstorageinfo(void)
{
    uint32_t index = 0;
    struct block_device *device;

    while ((device = blkdev_get(index)) != 0) {
        printf("%u: %s (%u sectors)\n", index, device->name,
               device->capacity_lba);
        ++index;
    }

    if (index == 0) {
        printf("No block devices registered\n");
    }
}

/** Parse arguments for the destructive single-sector disk test.
 * @param arguments Null-terminated text after the "disktest" command name.
 * @return None; prints usage or test status.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
void console_cmd_disktest(const char *arguments)
{
    uint64_t device_index, lba;
    const char *cursor;

    if (arguments == 0) {
        printf("Usage: disktest <device-index> <LBA>\n");
        return;
    }

    cursor = arguments;
    while (*cursor == ' ' || *cursor == '\t')
        ++cursor;
    cursor = parse_decimal(cursor, &device_index);
    if (cursor == 0) {
        printf("Usage: disktest <device-index> <LBA>\n");
        return;
    }
    if (*cursor != ' ' && *cursor != '\t') {
        printf("Usage: disktest <device-index> <LBA>\n");
        return;
    }
    while (*cursor == ' ' || *cursor == '\t')
        ++cursor;
    cursor = parse_decimal(cursor, &lba);
    if (cursor == 0) {
        printf("Usage: disktest <device-index> <LBA>\n");
        return;
    }
    while (*cursor == ' ' || *cursor == '\t')
        ++cursor;
    if (*cursor != 0) {
        printf("Usage: disktest <device-index> <LBA>\n");
        return;
    }

    disk_write_test(device_index, lba);
}
