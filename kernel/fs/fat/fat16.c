#include "fat16.h"
#include "fattime.h"
#include "vfat.h"
#include "rorthox/file.h"
#include "config.h"
#include "string/string.h"
#include "disk/disk.h"
#include "disk/streamer.h"
#include "memory/heap/kheap.h"
#include "memory/memory.h"
#include "status.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "include/kernel/klog.h"
#include "include/kernel/time/rtc.h"
#include <stdint.h>
#include <stddef.h>
#include <limits.h>

#define RORTHOX_FAT16_SIGNATURE 0x29
#define RORTHOX_FAT16_FAT_ENTRY_SIZE 0x02
#define RORTHOX_FAT16_BAD_SECTOR 0xFFF7
#define RORTHOX_FAT16_EOC_START 0xFFF8
#define RORTHOX_FAT16_UNUSED 0x00

// Will be internally (data structure) used
typedef unsigned int FAT_ITEM_TYPE;
#define FAT_ITEM_TYPE_DIRECTORY 0
#define FAT_ITEM_TYPE_FILE 1

// Fat directory entry attributes bitmask
#define FAT_FILE_READ_ONLY 0x01
#define FAT_FILE_HIDDEN 0x02
#define FAT_FILE_SYSTEM 0x04
#define FAT_FILE_VOLUME_LABEL 0x08
#define FAT_FILE_SUBDIRECTORY 0x10
#define FAT_FILE_ARCHIVED 0x20
#define FAT_FILE_DEVICE 0x40
#define FAT_FILE_RESERVED 0x80

struct fat_header_extended
{
    uint8_t drive_number;
    uint8_t win_nt_bit;
    uint8_t signatur;
    uint32_t volume_id;
    uint8_t volume_id_string[11];
    uint8_t system_id_string[8];
} __attribute__((packed));

struct fat_header
{
    uint8_t short_jmp_ins[3];
    uint8_t oem_identifier[8];
    uint16_t byte_per_secotr;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors; // How many sectors are reserved before our first file allocation table
    uint8_t fat_copies;
    uint16_t root_dir_entries;
    uint16_t number_of_sectors;
    uint8_t media_type;
    uint16_t sectors_per_fat;
    uint16_t sectors_per_track;
    uint16_t number_of_heads;
    uint32_t hidden_sectors;
    uint32_t sectors_big;
} __attribute__((packed));

// FAT header & entended header

struct fat_h
{
    struct fat_header primary_header;
    union fat_h_e
    {
        struct fat_header_extended extended_header; // is optional
    } shared;
};

// represents a file or a subdirectory
struct fat_directory_item
{
    uint8_t filename[8];
    uint8_t ext[3];    // Extension
    uint8_t attribute; // represents fat_file flags
    uint8_t reserved;
    uint8_t creation_time_tenths_of_a_sec;
    uint16_t creation_time;
    uint16_t creation_date;
    uint16_t last_access;
    uint16_t high_16_bits_first_cluster; // First cluster of the data for this directory item.
    uint16_t last_mod_time;
    uint16_t last_mod_date;
    uint16_t low_16_bits_first_cluster;
    uint32_t filesize;
} __attribute__((packed));

_Static_assert(sizeof(struct fat_header) == 36, "FAT header size");
_Static_assert(sizeof(struct fat_header_extended) == 26, "FAT extended header size");
_Static_assert(sizeof(struct fat_directory_item) == 32, "FAT directory entry size");
_Static_assert(offsetof(struct fat_directory_item, attribute) == 11, "FAT attributes");
_Static_assert(offsetof(struct fat_directory_item, low_16_bits_first_cluster) == 26, "FAT cluster");
_Static_assert(offsetof(struct fat_directory_item, filesize) == 28, "FAT size");
_Static_assert(offsetof(struct fat_directory_item, filename) == 0 && offsetof(struct fat_directory_item, ext) == 8,
               "FAT 8.3 name is one 11-byte field");

// The 8.3 name and extension of item as the one 11-byte field they are on disk.
static uint8_t *fat16_short_name(struct fat_directory_item *item)
{
    return (uint8_t *)item;
}

struct fat_directory
{
    struct fat_directory_item *item;
    int first_cluster;     // zero for the fixed root directory
    int total;             // raw entry slots represented in item, including deleted slots
    int sector_pos;        // first sector where this fat directory data is
    int ending_sector_pos; // last secotr of where this fat directory is storing other directories and files
    int read_only;         // its entry has the read-only attribute (never set for the root)
};

struct fat_item
{
    union
    {
        struct fat_directory_item *item;
        struct fat_directory *directory;
    };

    FAT_ITEM_TYPE type;
    int entry_pos;
};

struct fat_file_cursor
{
    uint32_t index;
    int cluster;
    int valid;
};

struct fat_file_descriptor
{
    struct fat_item *item;
    uint32_t pos; // current position in file
    struct fat_file_cursor cursor;
    int chain_count;
    int chain_tail;
    int chain_valid;
    FILE_MODE mode;
    struct disk *disk;
    struct fat_file_descriptor *next;
};

struct fat_private
{
    struct fat_h header;
    struct fat_directory root_directory;

    // Used to stream data clusters
    struct disk_stream *cluster_read_stream;
    // Used to stream the file allocation table
    struct disk_stream *fat_read_stream;
    unsigned char fat_cache[RORTHOX_SECTOR_SIZE];
    uint32_t fat_cache_sector;
    int fat_cache_valid;

    // Used in situations where we stream the directory
    struct disk_stream *directory_stream;
    struct fat_file_descriptor *descriptors;
    int write_ready;
    int mutation_disabled;
    int max_writable;
};

struct fat_directory_cursor
{
    struct disk *disk;
    int cluster;
    int sector;
    int slots;
    int index;
    int clusters;
    int loaded_sector;
    int lfn_partial;
    char buffer[RORTHOX_SECTOR_SIZE];
};

static int fat16_get_fat_entry(struct disk *disk, int cluster);
static int fat16_cluster_to_sector(struct fat_private *private, int cluster);
static int fat16_get_cluster_for_offset(struct disk *disk, int cluster, int offset);
static int fat16_directory_start(struct disk *disk, int cluster, struct fat_directory_cursor *cursor);
static int fat16_directory_next(struct fat_directory_cursor *cursor, struct fat_directory_item *item, int *pos);
static int fat16_prepare_write(struct disk *disk);
static int fat16_truncate(struct disk *disk, struct fat_item *item);
static struct fat_item *fat16_create(struct disk *disk, struct path_part *path);
static struct fat_item *fat16_create_extended(struct disk *disk, struct path_part *path);
static int fat16_check_file_chain(struct disk *disk, struct fat_file_descriptor *desc);
static int fat16_read_bytes(struct disk *disk, void *private, void *out, uint32_t count);
static int fat16_write_bytes(struct disk *disk, void *private, const void *in, uint32_t count);
static int fat16_seek_signed(void *private, int offset, FILE_SEEK_MODE whence);
static int fat16_readdir(struct disk *disk, struct path_part *path, uint32_t index, struct rorthox_dirent *out);
static int fat16_unlink(struct disk *disk, struct path_part *path);
static int fat16_mkdir(struct disk *disk, struct path_part *path);
static int fat16_rmdir(struct disk *disk, struct path_part *path);
static int fat16_rename(struct disk *disk, struct path_part *source, struct path_part *destination);
static int fat16_is_directory(struct disk *disk, struct path_part *path);

int fat16_resolve(struct disk *disk);
void *fat16_open(struct disk *disk, struct path_part *path, FILE_MODE mode);
static void *fat16_open_core(struct disk *disk, struct path_part *path, FILE_MODE mode, FILE_OPEN_POLICY policy);
int fat16_read(struct disk *disk, void *descriptor, uint32_t size, uint32_t nmemb, char *out_ptr);
int fat16_seek(void *private, uint32_t offset, FILE_SEEK_MODE seek_mode);
int fat16_stat(struct disk *disk, void *private, struct file_stat *stat);
int fat16_close(void *private);

static const struct filesystem fat16_fs =
    {
        .name = "FAT16",
        .resolve = fat16_resolve,
        .open = fat16_open,
        .open_policy = fat16_open_core,
        .read = fat16_read,
        .seek = fat16_seek,
        .stat = fat16_stat,
        .close = fat16_close,
        .read_bytes = fat16_read_bytes,
        .write_bytes = fat16_write_bytes,
        .seek_signed = fat16_seek_signed,
        .readdir = fat16_readdir,
        .unlink = fat16_unlink,
        .mkdir = fat16_mkdir,
        .rmdir = fat16_rmdir,
        .rename = fat16_rename,
        .is_directory = fat16_is_directory,
};

const struct filesystem *fat16_init(void)
{
    return &fat16_fs;
}

static int fat16_init_private(struct disk *disk, struct fat_private *private)
{
    memset(private, 0, sizeof(struct fat_private));
    private->cluster_read_stream = diskstreamer_new(disk->id);
    if (!private->cluster_read_stream)
    {
        return -ENOMEM;
    }
    private->fat_read_stream = diskstreamer_new(disk->id);
    if (!private->fat_read_stream)
    {
        return -ENOMEM;
    }
    private->directory_stream = diskstreamer_new(disk->id);
    if (!private->directory_stream)
    {
        return -ENOMEM;
    }
    return 0;
}

// The byte position of a sector, -EIO when it doesn't fit the streamer's int (that is, beyond 2 GiB).
static int fat16_sector_to_absolute(struct disk *disk, int sector)
{
    int64_t position = (int64_t)sector * disk->sector_size;
    return sector < 0 || position > INT_MAX ? -EIO : (int)position;
}

static int fat16_cluster_limit(struct disk *disk)
{
    struct fat_private *private = disk->fs_private;
    struct fat_header *h = &private->header.primary_header;
    uint32_t sectors = h->number_of_sectors ? h->number_of_sectors : h->sectors_big;
    uint32_t data = private->root_directory.ending_sector_pos;
    if (!h->sectors_per_cluster || sectors <= data)
    {
        return 0;
    }
    uint32_t count = (sectors - data) / h->sectors_per_cluster;
    uint32_t entries = (uint32_t) h->sectors_per_fat * disk->sector_size / 2;
    if (count < 4085 || count >= 65525 || count + 2 > entries)
    {
        return 0;
    }
    return count + 1;
}

static int fat16_valid_cluster(struct disk *disk, int cluster)
{
    return cluster >= 2 && cluster <= fat16_cluster_limit(disk) &&
           cluster != RORTHOX_FAT16_BAD_SECTOR && cluster < RORTHOX_FAT16_EOC_START;
}

static int fat16_directory_start(struct disk *disk, int cluster, struct fat_directory_cursor *cursor)
{
    struct fat_private *private = disk->fs_private;
    memset(cursor, 0, sizeof(*cursor));
    cursor->disk = disk;
    cursor->cluster = cluster;
    cursor->loaded_sector = -1;
    if (cluster)
    {
        if (!fat16_valid_cluster(disk, cluster))
        {
            return -EIO;
        }
        cursor->sector = fat16_cluster_to_sector(private, cluster);
        cursor->slots = private->header.primary_header.sectors_per_cluster * disk->sector_size / 32;
        cursor->clusters = 1;
    }
    else
    {
        cursor->sector = private->root_directory.sector_pos;
        cursor->slots = private->header.primary_header.root_dir_entries;
    }
    return 0;
}

// Returns one raw slot, zero at the allocated end, or a negative error.
static int fat16_directory_next(struct fat_directory_cursor *cursor, struct fat_directory_item *item, int *pos)
{
    struct disk *disk = cursor->disk;
    struct fat_private *private = disk->fs_private;
    if (cursor->index == cursor->slots)
    {
        if (!cursor->cluster)
        {
            return 0;
        }
        int next = fat16_get_fat_entry(disk, cursor->cluster);
        if (next < 0)
        {
            return next;
        }
        if (next >= RORTHOX_FAT16_EOC_START)
        {
            return 0;
        }
        if (!fat16_valid_cluster(disk, next) || ++cursor->clusters > fat16_cluster_limit(disk) - 1)
        {
            return -EIO;
        }
        cursor->cluster = next;
        cursor->sector = fat16_cluster_to_sector(private, next);
        cursor->index = 0;
    }
    uint64_t location = (uint64_t) cursor->sector * disk->sector_size + cursor->index * 32;
    if (location > INT_MAX - 32)
    {
        return -EIO;
    }
    *pos = location;
    if (!cursor->cluster)
    {
        memcpy(item, &private->root_directory.item[cursor->index], sizeof(*item));
    }
    else
    {
        int sector = *pos / disk->sector_size;
        if (cursor->loaded_sector != sector)
        {
            int res = diskstreamer_seek(private->directory_stream, sector * disk->sector_size);
            if (res < 0)
            {
                return res;
            }
            res = diskstreamer_read(private->directory_stream, cursor->buffer, disk->sector_size);
            if (res < 0)
            {
                return res;
            }
            cursor->loaded_sector = sector;
        }
        memcpy(item, cursor->buffer + *pos % disk->sector_size, sizeof(*item));
    }
    cursor->index++;
    return 1;
}

static int fat16_get_total_items_for_directory(struct disk *disk, uint32_t directory_start_sector)
{
    struct fat_private *private = disk->fs_private;
    uint32_t data = private->root_directory.ending_sector_pos;
    int sectors = private->header.primary_header.sectors_per_cluster;
    if (!sectors || directory_start_sector < data || (directory_start_sector - data) % sectors)
    {
        return -EIO;
    }
    uint32_t cluster = 2 + (directory_start_sector - data) / sectors;
    if (!fat16_valid_cluster(disk, cluster))
    {
        return -EIO;
    }
    struct fat_directory_cursor cursor;
    int res = fat16_directory_start(disk, cluster, &cursor);
    if (res < 0)
    {
        return res;
    }
    int total = 0;
    int pos;
    struct fat_directory_item item;
    while ((res = fat16_directory_next(&cursor, &item, &pos)) > 0)
    {
        if (!item.filename[0])
        {
            break;
        }
        if (total == INT_MAX / 32)
        {
            return -EIO;
        }
        total++;
    }
    return res < 0 ? res : total;
}

static int fat16_get_root_directory(struct disk *disk, struct fat_private *fat_private, struct fat_directory *directory)
{
    int res = 0;
    struct fat_directory_item *dir = 0x00;

    // calculate root directory position
    struct fat_header *primary_header = &fat_private->header.primary_header;
    int root_dir_sector_pos = (primary_header->fat_copies * primary_header->sectors_per_fat) + primary_header->reserved_sectors;
    int root_dir_entries = fat_private->header.primary_header.root_dir_entries;
    int root_dir_size = (root_dir_entries * sizeof(struct fat_directory_item));
    int total_sectors = root_dir_size / disk->sector_size;
    if (root_dir_size % disk->sector_size)
    {
        total_sectors += 1;
    }

    dir = kzalloc(root_dir_size);
    if (!dir)
    {
        res = -ENOMEM;
        goto out;
    }

    struct disk_stream *stream = fat_private->directory_stream;
    if (diskstreamer_seek(stream, fat16_sector_to_absolute(disk, root_dir_sector_pos)) != RORTHOX_ALL_OK)
    {
        res = -EIO;
        goto out;
    }

    if (diskstreamer_read(stream, dir, root_dir_size) != RORTHOX_ALL_OK)
    {
        res = -EIO;
        goto out;
    }

    int total_items = 0;
    while (total_items < root_dir_entries && dir[total_items].filename[0] != 0x00)
    {
        total_items++;
    }

    directory->item = dir;
    directory->total = total_items;
    directory->sector_pos = root_dir_sector_pos;
    directory->ending_sector_pos = root_dir_sector_pos + total_sectors;

out:
    if (res < 0)
        if (dir)
            kfree(dir);

    return res;
}

int fat16_resolve(struct disk *disk)
{
    int res = 0;
    struct disk_stream *stream = 0;
    struct fat_private *fat_private = kzalloc(sizeof(struct fat_private));
    if (!fat_private)
    {
        res = -ENOMEM;
        goto out;
    }
    res = fat16_init_private(disk, fat_private);
    if (res < 0)
    {
        goto out;
    }

    disk->fs_private = fat_private;

    stream = diskstreamer_new(disk->id);
    if (!stream)
    {
        res = -ENOMEM;
        goto out;
    }

    if (diskstreamer_read(stream, &fat_private->header, sizeof(fat_private->header)) != RORTHOX_ALL_OK)
    {
        res = -EIO;
        goto out;
    }

    // Does it have a valid fat16 signature
    if (fat_private->header.shared.extended_header.signatur != 0x29)
    {
        res = -EFSNOTUS; // we are not the one responsible for handeling whatever filesystem is on this disk
        goto out;
    }

    if (fat16_get_root_directory(disk, fat_private, &fat_private->root_directory) != RORTHOX_ALL_OK)
    {
        res = -EIO;
        goto out;
    }

    disk->filesystem = &fat16_fs;

out:
    if (stream)
    {
        diskstreamer_close(stream);
    }

    if (res < 0)
    {
        if (fat_private)
        {
            kfree(fat_private->root_directory.item);
            if (fat_private->directory_stream)
            {
                diskstreamer_close(fat_private->directory_stream);
            }
            if (fat_private->fat_read_stream)
            {
                diskstreamer_close(fat_private->fat_read_stream);
            }
            if (fat_private->cluster_read_stream)
            {
                diskstreamer_close(fat_private->cluster_read_stream);
            }
            kfree(fat_private);
        }
        disk->fs_private = 0;
        disk->filesystem = 0;
    }

    return res;
}

static void fat16_to_proper_string(char **out, const char *in, size_t size)
{
    size_t i = 0;
    // Remember unsed bytes will be spaces
    // Look for space of a null terminator
    while (*in != 0x00 && *in != 0x20)
    {
        **out = *in;
        *out += 1;
        in += 1;

        // We cant process anymore since we have exceeded the input buffer size
        if (i >= size - 1)
        {
            break;
        }
        i++;
    }

    // replace spaces thingy with null terminator
    **out = 0x00;
}

static void fat16_get_full_relative_filename(struct fat_directory_item *item, char *out, int max_len)
{
    memset(out, 0x00, max_len);
    char *out_tmp = out;
    fat16_to_proper_string(&out_tmp, (const char *)item->filename, sizeof(item->filename));
    if (item->ext[0] != 0x00 && item->ext[0] != 0x20)
    {
        *out_tmp++ = '.';
        fat16_to_proper_string(&out_tmp, (const char *)item->ext, sizeof(item->ext));
    }
}

struct fat_directory_item *fat_16_clone_directory_item(struct fat_directory_item *item, size_t size)
{
    struct fat_directory_item *item_copy = 0;
    if (size < sizeof(struct fat_directory_item))
    {
        return item_copy;
    }
    
    item_copy = kzalloc(size);
    if (!item_copy)
    {
        return 0;
    }

    memcpy(item_copy, item, size);
    return item_copy;
}

static uint32_t fat16_get_first_cluster(struct fat_directory_item *item)
{
    // FAT16 uses only the low word; the high cluster word belongs to FAT32.
    return item->low_16_bits_first_cluster;
}

static int fat16_cluster_to_sector(struct fat_private *private, int cluster)
{
    return private->root_directory.ending_sector_pos + ((cluster - 2) * private->header.primary_header.sectors_per_cluster);
}

static uint32_t fat16_get_first_fat_sector(struct fat_private *private)
{
    //  Very first file allocation table comes directly after the reserved sectors
    return private->header.primary_header.reserved_sectors;
}

static int fat16_get_fat_entry(struct disk *disk, int cluster)  
{
    int res = -1;
    struct fat_private *private = disk->fs_private;
    struct disk_stream *stream = private->fat_read_stream;
    if (!stream)
    {
        goto out;
    }

    uint32_t fat_table_position = fat16_get_first_fat_sector(private) * disk->sector_size;
    uint32_t position = fat_table_position + cluster * RORTHOX_FAT16_FAT_ENTRY_SIZE;
    uint32_t sector = position / RORTHOX_SECTOR_SIZE;
    uint32_t offset = position % RORTHOX_SECTOR_SIZE;
    if (!private->fat_cache_valid || private->fat_cache_sector != sector)
    {
        private->fat_cache_valid = 0;
        res = diskstreamer_seek(stream, sector * RORTHOX_SECTOR_SIZE);
        if (res < 0)
        {
            goto out;
        }
        res = diskstreamer_read(stream, private->fat_cache, sizeof(private->fat_cache));
        if (res < 0)
        {
            goto out;
        }
        private->fat_cache_sector = sector;
        private->fat_cache_valid = 1;
    }

    res = private->fat_cache[offset] | (private->fat_cache[offset + 1] << 8);

out:
    return res;
}

/*
    Get the correct cluster to use based on the starting cluster and the offset
*/
static int fat16_get_cluster_for_offset(struct disk *disk, int starting_cluster, int offset)
{
    struct fat_private *private = disk->fs_private;
    int bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
    if (offset < 0 || !bytes || !fat16_valid_cluster(disk, starting_cluster))
    {
        return -EIO;
    }
    int ahead = offset / bytes;
    if (ahead >= fat16_cluster_limit(disk) - 1)
    {
        return -EIO;
    }
    int cluster = starting_cluster;
    for (int i = 0; i < ahead; i++)
    {
        int next = fat16_get_fat_entry(disk, cluster);
        if (next < 0)
        {
            return next;
        }
        if (!fat16_valid_cluster(disk, next))
        {
            return -EIO;
        }
        cluster = next;
    }
    return cluster;
}

static int fat16_read_internal_from_stream(struct disk *disk, struct disk_stream *stream, int cluster, int offset, int total, void *out, struct fat_file_cursor *cursor)
{
    struct fat_private *private = disk->fs_private;
    int bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
    if (total < 0 || offset < 0 || total > INT_MAX - offset || !bytes)
    {
        return -EIO;
    }
    int index = offset / bytes;
    if (index >= fat16_cluster_limit(disk) - 1)
    {
        return -EIO;
    }
    int ahead = offset;
    if (cursor->valid && cursor->index <= (uint32_t) index)
    {
        cluster = cursor->cluster;
        ahead -= cursor->index * bytes;
    }
    int current = fat16_get_cluster_for_offset(disk, cluster, ahead);
    if (current < 0)
    {
        return current;
    }
    int within = offset % bytes;
    int traversed = offset / bytes + 1;
    while (total > 0)
    {
        int part = bytes - within;
        if (part > total)
        {
            part = total;
        }
        uint64_t pos = (uint64_t) fat16_cluster_to_sector(private, current) * disk->sector_size + within;
        if (pos > INT_MAX || (uint64_t) part > INT_MAX - pos)
        {
            return -EIO;
        }
        int res = diskstreamer_seek(stream, pos);
        if (res < 0)
        {
            return res;
        }
        res = diskstreamer_read(stream, out, part);
        if (res < 0)
        {
            return res;
        }
        total -= part;
        out = (char *) out + part;
        within = 0;
        if (total)
        {
            current = fat16_get_fat_entry(disk, current);
            if (current < 0)
            {
                return current;
            }
            if (!fat16_valid_cluster(disk, current) || ++traversed > fat16_cluster_limit(disk) - 1)
            {
                return -EIO;
            }
        }
    }
    // Commit only after the whole item/byte read succeeds, just like its position.
    cursor->index = traversed - 1;
    cursor->cluster = current;
    cursor->valid = 1;
    return 0;
}

static int fat16_read_internal(struct disk *disk, struct fat_file_descriptor *desc, int total, void *out)
{
    struct fat_private *fs_private = disk->fs_private;
    struct disk_stream *stream = fs_private->cluster_read_stream;
    return fat16_read_internal_from_stream(disk, stream, fat16_get_first_cluster(desc->item->item),
                                          desc->pos, total, out, &desc->cursor);
}

static void fat16_free_directory(struct fat_directory *directory)
{
    if (!directory)
    {
        return;
    }

    if (directory->item)
    {
        kfree(directory->item);
    }

    kfree(directory);
}

static void fat16_fat_item_free(struct fat_item *item)
{
    if (item->type == FAT_ITEM_TYPE_DIRECTORY)
    {
        fat16_free_directory(item->directory);
    }
    else if (item->type == FAT_ITEM_TYPE_FILE)
    {
        kfree(item->item);
    }
    // Else panic

    kfree(item);
}

struct fat_directory  *fat16_load_fat_directory(struct disk *disk, struct fat_directory_item *item)
{
    int res = 0;
    struct fat_directory *directory = 0;
    struct fat_private *fat_private = disk->fs_private;
    if (!(item->attribute & FAT_FILE_SUBDIRECTORY))
    {
        res = -EINVARG;
        goto out;
    }

    directory = kzalloc(sizeof(struct fat_directory));
    if (!directory)
    {
        res = -ENOMEM;
        goto out;
    }

    // calculate the cluster
    int cluster = fat16_get_first_cluster(item);
    if (!fat16_valid_cluster(disk, cluster))
    {
        res = -EIO;
        goto out;
    }
    directory->first_cluster = cluster;
    directory->read_only = (item->attribute & FAT_FILE_READ_ONLY) != 0;
    int cluster_sector = fat16_cluster_to_sector(fat_private, cluster);
    int total_items = fat16_get_total_items_for_directory(disk, cluster_sector);
    if (total_items < 0)
    {
        res = total_items;
        goto out;
    }
    if (total_items > 0x7FFFFFFF / (int) sizeof(struct fat_directory_item))
    {
        res = -EIO;
        goto out;
    }
    directory->total = total_items;
    if (total_items == 0)
    {
        goto out;
    }
    int directory_size = directory->total * sizeof(struct fat_directory_item);
    directory->item = kzalloc(directory_size);
    if (!directory->item)
    {
        res = -ENOMEM;
        goto out;
    }

    struct fat_directory_cursor cursor;
    res = fat16_directory_start(disk, cluster, &cursor);
    if (res < 0)
    {
        goto out;
    }
    for (int i = 0; i < total_items; i++)
    {
        int pos;
        res = fat16_directory_next(&cursor, &directory->item[i], &pos);
        if (res <= 0)
        {
            res = -EIO;
            goto out;
        }
    }
    res = 0;

out:
    if (res != RORTHOX_ALL_OK)
    {
        fat16_free_directory(directory);
        directory = 0;
    }
    return directory;
}

struct fat_item *fat16_new_fat_item_for_directory_item(struct disk *disk, struct fat_directory_item *item)
{
    struct fat_item *f_item = kzalloc(sizeof(struct fat_item)); // either a directory or a file
    if (!f_item)
    {
        return 0;
    }

    if (item->attribute & FAT_FILE_SUBDIRECTORY)
    {
        f_item->directory = fat16_load_fat_directory(disk, item);
        if (!f_item->directory)
        {
            kfree(f_item);
            return 0;
        }
        f_item->type = FAT_ITEM_TYPE_DIRECTORY;
        return f_item;
    }

    f_item->type = FAT_ITEM_TYPE_FILE;
    f_item->item = fat_16_clone_directory_item(item, sizeof(struct fat_directory_item));
    if (!f_item->item)
    {
        kfree(f_item);
        return 0;
    }

    return f_item;
}

static struct fat_item *fat16_find_item_in_directory(struct disk *disk, struct fat_directory *directory, const char *name)
{
    struct fat_item *f_item = ERR_PTR(-ENOENT);
    char tmp_filename[RORTHOX_MAX_PATH];
    for (int i = 0; i < directory->total; i++)
    {
        if (directory->item[i].filename[0] == 0x00)
        {
            break;
        }
        if (directory->item[i].filename[0] == 0xE5 ||
            (directory->item[i].attribute & FAT_FILE_VOLUME_LABEL))
        {
            continue;
        }
        // resolve the full relative filename for us
        fat16_get_full_relative_filename(&directory->item[i], tmp_filename, sizeof(tmp_filename));
        if (istrncmp(tmp_filename, name, sizeof(tmp_filename)) == 0)
        {
            // Found it let's create a new fat_item
            int pos;
            if (directory->first_cluster)
            {
                struct fat_private *private = disk->fs_private;
                int bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
                int cluster = fat16_get_cluster_for_offset(disk, directory->first_cluster, i * 32);
                if (cluster < 0)
                {
                    return ERR_PTR(cluster);
                }
                uint64_t location = (uint64_t) fat16_cluster_to_sector(private, cluster) * disk->sector_size + (i * 32) % bytes;
                if (location > INT_MAX - 32)
                {
                    return ERR_PTR(-EIO);
                }
                pos = location;
            }
            else
            {
                pos = directory->sector_pos * disk->sector_size + i * 32;
            }
            f_item = fat16_new_fat_item_for_directory_item(disk, &directory->item[i]);
            if (f_item)
            {
                f_item->entry_pos = pos;
            }
            return f_item ? f_item : ERR_PTR(-EIO);
        }
    }

    return f_item;
}

struct fat_item *fat16_get_directory_entry(struct disk *disk, struct path_part *path)
{
    struct fat_private *fat_private = disk->fs_private;
    struct fat_item *current_item = 0;
    struct fat_item *root_item = fat16_find_item_in_directory(disk, &fat_private->root_directory, path->part);
    // 0:/test.txt -> test.txt will be the path part, and will return fat_item for test.txt
    // 0:/abc/test.txt -> fat_item would be root "abc"
    if (IS_ERR(root_item))
    {
        current_item = root_item;
        goto out;
    }

    struct path_part *next_part = path->next;
    current_item = root_item;
    while(next_part != 0)
    {
        if (current_item->type != FAT_ITEM_TYPE_DIRECTORY)
        {
            fat16_fat_item_free(current_item);
            // A file where the path needs a directory.
            current_item = ERR_PTR(-ENOTDIR);
            break;
        }

        struct fat_item *tmp_item = fat16_find_item_in_directory(disk, current_item->directory, next_part->part);
        fat16_fat_item_free(current_item);
        current_item = tmp_item;
        if (IS_ERR(current_item))
        {
            break;
        }
        next_part = next_part->next;
    }

out:
    return current_item;
}

struct fat_record
{
    struct fat_directory_item entry;
    int pos;
    int lfn_valid;
    int lfn_present;
    int lfn_count;     // long-name slots right before the record, positions in lfn_pos
    int lfn_pos[20];
    char name[256];
    char short_name[13];
};

// IF=0, kernel addresses only. Each call consumes one complete record without retaining a directory.
static int fat16_scan_record(struct fat_directory_cursor *cursor, struct fat_record *record)
{
    struct vfat_lfn lfn;
    vfat_lfn_reset(&lfn);
    lfn.started = cursor->lfn_partial;
    cursor->lfn_partial = 0;
    record->lfn_count = 0;
    for (;;)
    {
        int res = fat16_directory_next(cursor, &record->entry, &record->pos);
        if (res <= 0)
        {
            return res;
        }
        if ((cursor->clusters ? (cursor->clusters - 1) * cursor->slots : 0) + cursor->index > 65536)
        {
            return -EIO;
        }
        uint8_t *raw = (uint8_t *)&record->entry;
        if (!raw[0])
        {
            return 0;
        }
        if (raw[0] == 0xE5)
        {
            vfat_lfn_reset(&lfn);
            record->lfn_count = 0;
            continue;
        }
        if ((raw[11] & 0x3F) == 0x0F)
        {
            vfat_lfn_feed(&lfn, raw);
            if (record->lfn_count < 20)
            {
                record->lfn_pos[record->lfn_count] = record->pos;
            }
            record->lfn_count++;
            continue;
        }
        if ((raw[11] & FAT_FILE_VOLUME_LABEL) || memcmp(raw, ".          ", 11) == 0 ||
            memcmp(raw, "..         ", 11) == 0)
        {
            vfat_lfn_reset(&lfn);
            record->lfn_count = 0;
            continue;
        }
        if ((raw[11] & FAT_FILE_SUBDIRECTORY) &&
            !fat16_valid_cluster(cursor->disk, fat16_get_first_cluster(&record->entry)))
        {
            return -EIO;
        }
        vfat_short_name(raw, record->short_name);
        record->lfn_present = lfn.started;
        record->lfn_valid = vfat_lfn_finish(&lfn, raw);
        strncpy(record->name, record->lfn_valid ? lfn.name : record->short_name, sizeof(record->name));
        return 1;
    }
}

// <avoid> (nonzero): a directory cluster that must not be passed through or be the parent: -EINVARG.
static int fat16_lookup_extended_core(struct disk *disk, struct path_part *path, int *parent,
                                      struct fat_record *target, struct fat_record *directory, int parent_only,
                                      int avoid)
{
    int cluster = 0;
    int depth = 0;
    if (!path)
    {
        return -EINVARG;
    }
    for (; path; path = path->next)
    {
        if (++depth > RORTHOX_FS_COMPONENTS_MAX || !vfat_name_valid(path->part))
        {
            return -EINVARG;
        }
        if (parent_only && !path->next)
        {
            *parent = cluster;
            return 0;
        }
        struct fat_directory_cursor cursor;
        int res = fat16_directory_start(disk, cluster, &cursor);
        if (res < 0)
        {
            return res;
        }
        struct fat_record record;
        int found = 0;
        while ((res = fat16_scan_record(&cursor, &record)) > 0)
        {
            if (!vfat_short_match((uint8_t *)&record.entry, path->part) &&
                !(record.lfn_valid && istrncmp(record.name, path->part, sizeof(record.name)) == 0))
            {
                continue;
            }
            if (found && target->pos != record.pos)
            {
                return -EIO;
            }
            *target = record;
            found = 1;
        }
        if (res < 0 || !found)
        {
            return res < 0 ? res : -ENOENT;
        }
        *parent = cluster;
        if (path->next)
        {
            if (!(target->entry.attribute & FAT_FILE_SUBDIRECTORY))
            {
                return -ENOTDIR;
            }
            cluster = fat16_get_first_cluster(&target->entry);
            if (avoid && cluster == avoid)
            {
                return -EINVARG;
            }
            if (directory)
            {
                *directory = *target;
            }
        }
    }
    return 0;
}

static int fat16_lookup_extended(struct disk *disk, struct path_part *path, int *parent,
                                 struct fat_record *target)
{
    return fat16_lookup_extended_core(disk, path, parent, target, 0, 0, 0);
}

// Count/validate the chain without reading directory data; remember the cursor's cluster.
static int fat16_directory_at(struct disk *disk, int first, uint32_t index, struct fat_directory_cursor *cursor)
{
    struct fat_private *private = disk->fs_private;
    uint32_t slots = first ? private->header.primary_header.sectors_per_cluster * disk->sector_size / 32 :
        private->header.primary_header.root_dir_entries;
    uint32_t count = slots;
    uint32_t start = index ? index - 1 : 0;
    int selected = first;
    if (first)
    {
        count = 0;
        int cluster = first;
        for (;;)
        {
            if (!fat16_valid_cluster(disk, cluster) || !slots || count > 65536 - slots)
            {
                return -EIO;
            }
            if (start >= count && start - count < slots)
            {
                selected = cluster;
            }
            count += slots;
            int next = fat16_get_fat_entry(disk, cluster);
            if (next < 0)
            {
                return next;
            }
            if (next >= RORTHOX_FAT16_EOC_START)
            {
                break;
            }
            cluster = next;
        }
    }
    if (index >= count)
    {
        return index == count ? 0 : -EINVARG;
    }
    int res = fat16_directory_start(disk, selected, cursor);
    if (res < 0)
    {
        return res;
    }
    cursor->index = first ? start % slots : start;
    cursor->clusters = first ? start / slots + 1 : 0;
    if (index)
    {
        struct fat_directory_item previous;
        int pos;
        res = fat16_directory_next(cursor, &previous, &pos);
        if (res <= 0)
        {
            return res < 0 ? res : -EIO;
        }
        cursor->lfn_partial = previous.filename[0] && previous.filename[0] != 0xE5 && previous.attribute == 0x0F;
    }
    return 1;
}

// Validate allocated storage before allocating the collision bitmap, even past a 0x00 tail.
static int fat16_alias_slots(struct disk *disk, int first)
{
    struct fat_private *private = disk->fs_private;
    if (!first)
    {
        return private->header.primary_header.root_dir_entries;
    }
    uint32_t slots = private->header.primary_header.sectors_per_cluster * disk->sector_size / 32;
    uint32_t count = 0;
    int cluster = first;
    for (;;)
    {
        if (!fat16_valid_cluster(disk, cluster) || !slots || slots > 65536 || count > 65536 - slots)
        {
            return -EIO;
        }
        count += slots;
        int next = fat16_get_fat_entry(disk, cluster);
        if (next < 0)
        {
            return next;
        }
        if (next >= RORTHOX_FAT16_EOC_START)
        {
            return count;
        }
        cluster = next;
    }
}

// IF=0, kernel addresses only. No disk writes; release all alias state before publication.
// A name that isn't a direct 8.3 name gets a tail that is free among the aliases and long names
// of <parent>; whether <name> itself exists is not checked here, so a caller resolves existing
// names first and chooses an alias only for a name that is free. A direct 8.3 name already used as
// an alias or a label is -EEXIST.
static int fat16_choose_alias(struct disk *disk, int parent, const char *name, uint8_t alias[11], int *lfn_count)
{
    if (!disk || !disk->fs_private || !alias || !lfn_count)
    {
        return -EINVARG;
    }
    struct vfat_alias basis;
    int res = vfat_alias_basis(name, &basis);
    if (res < 0)
    {
        return res;
    }
    int slots = fat16_alias_slots(disk, parent);
    if (slots < 0)
    {
        return slots;
    }
    uint32_t limit = 2 * (uint32_t)slots + 1;
    if (limit > 999999)
    {
        limit = 999999;
    }
    uint8_t *bitmap = basis.direct ? 0 : kzalloc((limit + 7) / 8);
    if (!basis.direct && !bitmap)
    {
        return -ENOMEM;
    }
    uint8_t candidate[32] = {0};
    vfat_alias_candidate(&basis, basis.direct ? 0 : 1, candidate);
    char spelling[13];
    vfat_short_name(candidate, spelling);
    struct fat_directory_cursor cursor;
    res = fat16_directory_start(disk, parent, &cursor);
    if (res < 0)
    {
        goto out;
    }
    struct vfat_lfn lfn;
    vfat_lfn_reset(&lfn);
    struct fat_directory_item item;
    int pos;
    int scanned = 0;
    while ((res = fat16_directory_next(&cursor, &item, &pos)) > 0)
    {
        // The directory was sized above; a longer walk means the media changed in between.
        if (++scanned > slots)
        {
            res = -EIO;
            goto out;
        }
        uint8_t *raw = (uint8_t *)&item;
        if (!raw[0])
        {
            break;
        }
        if (raw[0] == 0xE5)
        {
            vfat_lfn_reset(&lfn);
            continue;
        }
        if (item.attribute == 0x0F)
        {
            vfat_lfn_feed(&lfn, raw);
            continue;
        }
        int supported = !(item.attribute & FAT_FILE_VOLUME_LABEL) && vfat_lfn_finish(&lfn, raw);
        if (basis.direct)
        {
            if (istrncmp((char *)raw, (char *)candidate, 11) == 0 ||
                (supported && istrncmp(lfn.name, spelling, 256) == 0))
            {
                res = -EEXIST;
                goto out;
            }
        }
        else
        {
            char short_name[13];
            // Not a "" literal: kernel.bin is linked without merging strings, and the ELF link that the
            // symbol tests compare with it would put an empty string inside another one.
            char no_name[1] = {0};
            vfat_short_name(raw, short_name);
            for (int i = 0; i < 2; i++)
            {
                uint32_t n = vfat_alias_number(&basis, i ? (supported ? lfn.name : no_name) : short_name);
                if (n && n <= limit)
                {
                    vfat_alias_candidate(&basis, n, candidate);
                    if (!i && istrncmp((char *)raw, (char *)candidate, 11) != 0)
                    {
                        continue;
                    }
                    bitmap[(n - 1) / 8] |= 1 << ((n - 1) % 8);
                }
            }
        }
        vfat_lfn_reset(&lfn);
    }
    if (res < 0)
    {
        goto out;
    }
    uint32_t tail = 0;
    if (!basis.direct)
    {
        for (tail = 1; tail <= limit; tail++)
        {
            if (!(bitmap[(tail - 1) / 8] & (1 << ((tail - 1) % 8))))
            {
                break;
            }
        }
        if (tail > limit)
        {
            res = -ENOSPC;
            goto out;
        }
    }
    res = vfat_alias_candidate(&basis, tail, alias);
    if (!res)
    {
        *lfn_count = basis.lfn ? (strlen(name) + 12) / 13 : 0;
    }
out:
    if (bitmap)
    {
        kfree(bitmap);
    }
    return res;
}

static int fat16_readdir(struct disk *disk, struct path_part *path, uint32_t index, struct rorthox_dirent *out)
{
    struct fat_record record;
    int cluster = 0, parent;
    if (path)
    {
        int res = fat16_lookup_extended(disk, path, &parent, &record);
        if (res < 0)
        {
            return res;
        }
        if (!(record.entry.attribute & FAT_FILE_SUBDIRECTORY))
        {
            return -ENOTDIR;
        }
        cluster = fat16_get_first_cluster(&record.entry);
    }
    struct fat_directory_cursor cursor;
    int res = fat16_directory_at(disk, cluster, index, &cursor);
    if (res <= 0)
    {
        return res;
    }
    // A cursor inside an LFN run has no first fragment: return its short alias, never a partial name.
    res = fat16_scan_record(&cursor, &record);
    if (res <= 0)
    {
        return res;
    }
    memset(out, 0, sizeof(*out));
    out->filesize = record.entry.attribute & FAT_FILE_SUBDIRECTORY ? 0 : record.entry.filesize;
    out->attributes = record.entry.attribute;
    strncpy(out->name, record.name, sizeof(out->name));
    strncpy(out->short_name, record.short_name, sizeof(out->short_name));
    return (cursor.clusters ? (cursor.clusters - 1) * cursor.slots : 0) + cursor.index;
}

static int fat16_is_directory(struct disk *disk, struct path_part *path)
{
    struct fat_record record;
    int parent;
    int res = fat16_lookup_extended(disk, path, &parent, &record);
    if (res < 0)
    {
        return res;
    }
    return record.entry.attribute & FAT_FILE_SUBDIRECTORY ? 0 : -ENOTDIR;
}

static struct fat_item *fat16_get_extended_file(struct disk *disk, struct path_part *path, int writing)
{
    struct fat_record record;
    int parent;
    int res = fat16_lookup_extended(disk, path, &parent, &record);
    if (res < 0)
    {
        return ERR_PTR(res);
    }
    if (record.entry.attribute & FAT_FILE_SUBDIRECTORY)
    {
        return ERR_PTR(-EISDIR);
    }
    if (writing)
    {
        if (record.lfn_present && !record.lfn_valid)
        {
            return ERR_PTR(-EIO);
        }
        res = fat16_alias_slots(disk, parent);
        if (res < 0)
        {
            return ERR_PTR(res);
        }
    }
    struct fat_item *item = fat16_new_fat_item_for_directory_item(disk, &record.entry);
    if (!item)
    {
        return ERR_PTR(-ENOMEM);
    }
    item->entry_pos = record.pos;
    return item;
}

void *fat16_open(struct disk *disk, struct path_part *path, FILE_MODE mode)
{
    return fat16_open_core(disk, path, mode, FILE_OPEN_LEGACY);
}

static void *fat16_open_core(struct disk *disk, struct path_part *path, FILE_MODE mode, FILE_OPEN_POLICY policy)
{
    if (policy > FILE_OPEN_EXTENDED)
    {
        return ERR_PTR(-EINVARG);
    }
    struct fat_file_descriptor *descriptor = 0;
    int err_code = 0;
    if (mode > FILE_MODE_APPEND)
    {
        return ERR_PTR(-EINVARG);
    }
    if (mode != FILE_MODE_READ && policy == FILE_OPEN_LEGACY)
    {
        err_code = fat16_prepare_write(disk);
        if (err_code < 0)
        {
            goto err_out;
        }
    }

    descriptor = kzalloc(sizeof(struct fat_file_descriptor));
    if (!descriptor)
    {
        err_code = -ENOMEM;
        goto err_out;
    }

    descriptor->item = policy == FILE_OPEN_EXTENDED ? fat16_get_extended_file(disk, path, mode != FILE_MODE_READ) :
        fat16_get_directory_entry(disk, path);
    if (descriptor->item == ERR_PTR(-ENOENT) && mode != FILE_MODE_READ)
    {
        descriptor->item = policy == FILE_OPEN_EXTENDED ? fat16_create_extended(disk, path) : fat16_create(disk, path);
    }
    else if (!IS_ERR(descriptor->item) && mode != FILE_MODE_READ)
    {
        if (descriptor->item->type != FAT_ITEM_TYPE_FILE)
        {
            err_code = -EISDIR;
            goto err_out;
        }
        if (descriptor->item->item->attribute & FAT_FILE_READ_ONLY)
        {
            err_code = -ERDONLY;
            goto err_out;
        }
        if (policy == FILE_OPEN_EXTENDED)
        {
            err_code = fat16_prepare_write(disk);
            if (err_code < 0)
            {
                goto err_out;
            }
        }
        err_code = mode == FILE_MODE_WRITE ? fat16_truncate(disk, descriptor->item) :
                   fat16_check_file_chain(disk, descriptor);
        if (err_code < 0)
        {
            goto err_out;
        }
    }
    if (IS_ERR(descriptor->item))
    {
        err_code = PTR_ERR(descriptor->item);
        goto err_out;
    }

    if (mode != FILE_MODE_READ && !descriptor->item->item->filesize)
    {
        descriptor->chain_valid = 1;
    }
    descriptor->pos = mode == FILE_MODE_APPEND ? descriptor->item->item->filesize : 0;
    descriptor->mode = mode;
    descriptor->disk = disk;
    struct fat_private *private = disk->fs_private;
    descriptor->next = private->descriptors;
    private->descriptors = descriptor;
    return descriptor;
err_out:
    if (descriptor)
    {
        if (descriptor->item && !IS_ERR(descriptor->item))
        {
            fat16_fat_item_free(descriptor->item);
        }
        kfree(descriptor);
    }
    return ERR_PTR(err_code);
}

static void fat16_free_file_descriptor(struct fat_file_descriptor *desc)
{
    struct fat_private *private = desc->disk->fs_private;
    struct fat_file_descriptor **link = &private->descriptors;
    while (*link && *link != desc)
    {
        link = &(*link)->next;
    }
    if (*link)
    {
        *link = desc->next;
    }
    fat16_fat_item_free(desc->item);
    kfree(desc);
}

int fat16_close(void *private)
{
    fat16_free_file_descriptor((struct fat_file_descriptor*) private);

    return 0;
}

int fat16_stat(struct disk *disk, void *private, struct file_stat *stat)
{
    int res = 0;
    struct fat_file_descriptor *descriptor = (struct fat_file_descriptor*) private;
    struct fat_item *desc_item = descriptor->item;
    if (desc_item->type != FAT_ITEM_TYPE_FILE)
    {
        res = -EISDIR;
        goto out;
    }

    struct fat_directory_item *ritem = desc_item->item;
    stat->filesize = ritem->filesize;
    stat->flags = 0x00;

    if (ritem->attribute & FAT_FILE_READ_ONLY)
    {
        stat->flags |= FILE_STAT_READ_ONLY; // set the flag if is
    }
    
out:
    return res;
}

// Return the amount of nmemb's that where successfully read
int fat16_read(struct disk *disk, void *descriptor, uint32_t size, uint32_t nmemb, char *out_ptr)
{
    struct fat_file_descriptor *fat_desc = descriptor;
    if (fat_desc->item->type != FAT_ITEM_TYPE_FILE)
    {
        return -EINVARG;
    }
    struct fat_directory_item *item = fat_desc->item->item;
    if (fat_desc->pos > item->filesize)
    {
        return -EIO;
    }

    int count = 0;
    for (uint32_t i = 0; i < nmemb; i++)
    {
        uint32_t left = item->filesize - fat_desc->pos;
        if (left == 0)
        {
            break;
        }
        uint32_t bytes = size < left ? size : left;
        if (fat_desc->pos > 0x7FFFFFFF || bytes > 0x7FFFFFFF - fat_desc->pos)
        {
            return -EIO;
        }
        int res = fat16_read_internal(disk, fat_desc, bytes, out_ptr);
        if (res < 0)
        {
            // A failed internal read may have copied a prefix; the destination is not rolled back.
            return res;
        }

        fat_desc->pos += bytes;
        out_ptr += bytes;
        if (bytes != size)
        {
            break;
        }
        count++;
    }

    return count;
}

int fat16_seek(void *private, uint32_t offset, FILE_SEEK_MODE seek_mode)
{
    int res = 0;
    struct fat_file_descriptor *desc = private;
    struct fat_item *desc_item = desc->item;
    if (desc->item->type != FAT_ITEM_TYPE_FILE)
    {
        res = -EINVARG;
        goto out;
    }

    struct fat_directory_item *ritem = desc_item->item;
    switch (seek_mode)
    {
        case SEEK_SET:
            if (offset > ritem->filesize)
            {
                res = -EIO;
                goto out;
            }
            if (offset < desc->pos)
            {
                desc->cursor.valid = 0;
            }
            desc->pos = offset;
        break;

        case SEEK_END:
            res = -EUNIMP; // un-implemented
        break;

        case SEEK_CUR:
            if (desc->pos > ritem->filesize || offset > ritem->filesize - desc->pos)
            {
                res = -EIO;
                goto out;
            }
            desc->pos += offset;
        break;

        default:
            res = -EINVARG;
        break;
    }

out:
    return res;
}

static int fat16_prepare_write(struct disk *disk)
{
    struct fat_private *private = disk->fs_private;
    private->fat_cache_valid = 0;
    if (private->mutation_disabled)
    {
        return -EIO;
    }
    if (private->write_ready)
    {
        return 0;
    }
    unsigned int capacity;
    int res = disk_write_capacity(disk, &capacity);
    if (res < 0)
    {
        return res;
    }
    struct fat_header *h = &private->header.primary_header;
    uint64_t root = (uint64_t) h->reserved_sectors + (uint64_t) h->fat_copies * h->sectors_per_fat;
    uint64_t data = root + ((uint32_t) h->root_dir_entries * 32 + 511) / 512;
    int limit = fat16_cluster_limit(disk);
    if (disk->sector_size != 512 || h->byte_per_secotr != 512 ||
        !h->sectors_per_cluster || (h->sectors_per_cluster & (h->sectors_per_cluster - 1)) ||
        h->fat_copies != 2 || !h->reserved_sectors || !h->sectors_per_fat ||
        !h->root_dir_entries || h->hidden_sectors || !limit ||
        data != (uint64_t) private->root_directory.ending_sector_pos || data > capacity || data * 512 > INT_MAX)
    {
        return -EIO;
    }
    uint32_t sectors = capacity;
    if (sectors > (uint32_t) INT_MAX / 512)
    {
        sectors = INT_MAX / 512;
    }
    if (sectors > 0x10000000)
    {
        sectors = 0x10000000;
    }
    uint32_t available = sectors > data ? (sectors - (uint32_t) data) / h->sectors_per_cluster : 0;
    private->max_writable = available + 1 < (uint32_t) limit ? available + 1 : (uint32_t) limit;
    char first[512];
    char second[512];
    for (int i = 0; i < h->sectors_per_fat; i++)
    {
        res = disk_read_block(disk, h->reserved_sectors + i, 1, first);
        if (res < 0)
        {
            return res;
        }
        res = disk_read_block(disk, h->reserved_sectors + h->sectors_per_fat + i, 1, second);
        if (res < 0)
        {
            return res;
        }
        if (memcmp(first, second, sizeof(first)) != 0)
        {
            return -EIO;
        }
    }
    private->write_ready = 1;
    return 0;
}

static int fat16_write_at(struct disk *disk, int pos, const void *data, int bytes)
{
    struct fat_private *private = disk->fs_private;
    int res = diskstreamer_seek(private->directory_stream, pos);
    if (res == 0)
    {
        res = diskstreamer_write(private->directory_stream, data, bytes);
    }
    if (res < 0)
    {
        // -EINVARG with the position unmoved: the request was refused before any sector went to the drive
        if (res != -EINVARG || private->directory_stream->pos != pos)
        {
            private->fat_cache_valid = 0;
            private->mutation_disabled = 1;
        }
        return -EIO;
    }
    return 0;
}

static int fat16_flush(struct disk *disk)
{
    struct fat_private *private = disk->fs_private;
    if (disk_flush(disk) < 0)
    {
        klog_warn("fat16", "disk flush failed, writes are off until reboot");
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
        return -EIO;
    }
    return 0;
}

static int fat16_set_entry(struct disk *disk, int copy, int cluster, uint16_t value)
{
    struct fat_private *private = disk->fs_private;
    private->fat_cache_valid = 0;
    struct fat_header *h = &private->header.primary_header;
    int pos = (h->reserved_sectors + copy * h->sectors_per_fat) * disk->sector_size + cluster * 2;
    return fat16_write_at(disk, pos, &value, sizeof(value));
}

static void fat16_publish(struct disk *disk, int pos, struct fat_directory_item *item)
{
    struct fat_private *private = disk->fs_private;
    struct fat_directory *root = &private->root_directory;
    int start = root->sector_pos * disk->sector_size;
    int offset = pos - start;
    if (offset >= 0 && offset < private->header.primary_header.root_dir_entries * 32 && offset % 32 == 0)
    {
        int slot = offset / 32;
        root->item[slot] = *item;
        if (root->total <= slot)
        {
            root->total = slot + 1;
        }
    }
    for (struct fat_file_descriptor *desc = private->descriptors; desc; desc = desc->next)
    {
        if (desc->item->type == FAT_ITEM_TYPE_FILE && desc->item->entry_pos == pos)
        {
            // item is never unwritten: fat16_stage_record publishes only the count records its caller encoded.
            // NOLINTNEXTLINE(clang-analyzer-core.UndefinedBinaryOperatorResult)
            if (desc->item->item->filesize != item->filesize ||
                fat16_get_first_cluster(desc->item->item) != fat16_get_first_cluster(item))
            {
                desc->cursor.valid = 0;
                desc->chain_valid = 0;
            }
            *desc->item->item = *item;
        }
    }
}

static int fat16_commit_item(struct disk *disk, int pos, struct fat_directory_item *item)
{
    int res = fat16_write_at(disk, pos, item, sizeof(*item));
    if (res < 0)
    {
        return res;
    }
    res = fat16_flush(disk);
    if (res == 0)
    {
        fat16_publish(disk, pos, item);
    }
    return res;
}

// The time of the operation that is running. IF=0, fs_lock held; rtc_read never blocks. One call
// per operation: at most one clock read per syscall. A clock that can't be read gives 1980-01-01.
static void fat16_now(struct fat_stamp *now)
{
    static int warned;
    struct rorthox_time time;
    if (rtc_read(&time) == 0 && fat_time_encode(&time, now) == 0)
    {
        return;
    }
    now->date = FAT_EPOCH_DATE;
    now->time = 0;
    now->tenths = 0;
    if (!warned)
    {
        warned = 1;
        klog_warn("fat16", "clock unreadable, new times are 1980-01-01");
    }
}

static void fat16_modified(struct fat_directory_item *item, const struct fat_stamp *now)
{
    item->attribute |= FAT_FILE_ARCHIVED;
    item->last_mod_date = now->date;
    item->last_mod_time = now->time;
    item->last_access = now->date;
}

// A new entry: created and last modified now. The attribute is the caller's.
static void fat16_created(struct fat_directory_item *item, const struct fat_stamp *now)
{
    item->creation_time_tenths_of_a_sec = now->tenths;
    item->creation_time = now->time;
    item->creation_date = now->date;
    item->last_mod_date = now->date;
    item->last_mod_time = now->time;
    item->last_access = now->date;
}

// Reserve the full list before changing any sector. The bitmap detects loops before reclaim.
static int fat16_collect_chain(struct disk *disk, struct fat_directory_item *item, uint16_t **out, int *count)
{
    struct fat_private *private = disk->fs_private;
    *out = 0;
    *count = 0;
    if (item->high_16_bits_first_cluster)
    {
        return -EIO;
    }
    if (item->filesize > INT_MAX)
    {
        return -EFBIG;
    }
    int capacity = private->max_writable - 1;
    uint16_t *chain = 0;
    unsigned char *seen = 0;
    if (capacity > 0)
    {
        chain = kzalloc(capacity * sizeof(uint16_t) + (private->max_writable + 8) / 8);
        if (!chain)
        {
            return -ENOMEM;
        }
        seen = (unsigned char *) (chain + capacity);
    }
    int current = item->low_16_bits_first_cluster;
    int res = 0;
    while (current)
    {
        if (!fat16_valid_cluster(disk, current) || current > private->max_writable ||
            *count >= capacity || (seen[current / 8] & (1 << (current % 8))))
        {
            res = -EIO;
            goto out;
        }
        seen[current / 8] |= 1 << (current % 8);
        chain[(*count)++] = current;
        int next = fat16_get_fat_entry(disk, current);
        if (next < 0)
        {
            res = next;
            goto out;
        }
        if (next >= RORTHOX_FAT16_EOC_START)
        {
            break;
        }
        if (!fat16_valid_cluster(disk, next))
        {
            res = -EIO;
            goto out;
        }
        current = next;
    }
    uint32_t bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
    uint32_t needed = item->filesize / bytes + (item->filesize % bytes != 0);
    if ((uint32_t) *count < needed)
    {
        res = -EIO;
        goto out;
    }
    *out = chain;
    return 0;
out:
    kfree(chain);
    return res;
}

static int fat16_check_file_chain(struct disk *disk, struct fat_file_descriptor *desc)
{
    if (desc->chain_valid)
    {
        return 0;
    }
    struct fat_private *private = disk->fs_private;
    struct fat_directory_item *item = desc->item->item;
    if (item->high_16_bits_first_cluster)
    {
        return -EIO;
    }
    if (item->filesize > INT_MAX)
    {
        return -EFBIG;
    }
    uint32_t bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
    int count = item->filesize / bytes + (item->filesize % bytes != 0);
    int current = item->low_16_bits_first_cluster;
    int tail = 0;
    if (count > private->max_writable - 1 || (!count && current))
    {
        return -EIO;
    }
    // An exact count followed by EOC rejects loops without retaining the chain.
    for (int i = 0; i < count; i++)
    {
        if (!fat16_valid_cluster(disk, current) || current > private->max_writable)
        {
            return -EIO;
        }
        tail = current;
        int next = fat16_get_fat_entry(disk, current);
        if (next < 0)
        {
            return next;
        }
        if (i + 1 == count && next < RORTHOX_FAT16_EOC_START)
        {
            return -EIO;
        }
        current = next;
    }
    desc->chain_count = count;
    desc->chain_tail = tail;
    desc->chain_valid = 1;
    return 0;
}

static int fat16_truncate(struct disk *disk, struct fat_item *item)
{
    uint16_t *chain;
    int count;
    int res = fat16_collect_chain(disk, item->item, &chain, &count);
    if (res < 0)
    {
        return res;
    }
    struct fat_directory_item empty = *item->item;
    empty.low_16_bits_first_cluster = 0;
    empty.filesize = 0;
    struct fat_stamp now;
    fat16_now(&now);
    fat16_modified(&empty, &now);
    res = fat16_commit_item(disk, item->entry_pos, &empty);
    if (res < 0)
    {
        goto out;
    }
    *item->item = empty;
    for (int copy = 0; count && copy < 2; copy++)
    {
        for (int i = 0; i < count; i++)
        {
            res = fat16_set_entry(disk, copy, chain[i], 0);
            if (res < 0)
            {
                goto out;
            }
        }
        res = fat16_flush(disk);
        if (res < 0)
        {
            goto out;
        }
    }
out:
    kfree(chain);
    return res;
}

static int fat16_is_lfn(struct fat_directory_item *item)
{
    return item->filename[0] && item->filename[0] != 0xE5 && (item->attribute & 0x3F) == 0x0F;
}

static struct fat_item *fat16_create(struct disk *disk, struct path_part *path)
{
    struct fat_private *private = disk->fs_private;
    struct fat_directory *directory = &private->root_directory;
    struct fat_item *parent = 0;
    struct fat_item *result = 0;
    int res = 0;
    while (path->next)
    {
        struct fat_item *next = fat16_find_item_in_directory(disk, directory, path->part);
        if (parent)
        {
            fat16_fat_item_free(parent);
            parent = 0;
        }
        if (IS_ERR(next))
        {
            res = PTR_ERR(next);
            goto out;
        }
        parent = next;
        if (parent->type != FAT_ITEM_TYPE_DIRECTORY)
        {
            res = -EINVARG;
            goto out;
        }
        directory = parent->directory;
        path = path->next;
    }
    // A read-only directory takes no new entries, as for syscalls 25 and 22.
    if (directory->read_only)
    {
        res = -ERDONLY;
        goto out;
    }
    struct fat_directory_cursor cursor;
    res = fat16_directory_start(disk, directory->first_cluster, &cursor);
    if (res < 0)
    {
        goto out;
    }
    struct fat_directory_item entry;
    int pos;
    int slot = -1;
    int previous_lfn = 0;
    while ((res = fat16_directory_next(&cursor, &entry, &pos)) > 0)
    {
        if (!entry.filename[0])
        {
            if (slot < 0 && previous_lfn)
            {
                // Long-name entries with no short entry after them: broken directory
                res = -EIO;
                goto out;
            }
            if (slot < 0)
            {
                slot = pos;
                res = fat16_directory_next(&cursor, &entry, &pos);
                if (res < 0 || (res > 0 && entry.filename[0]))
                {
                    res = -EIO;
                    goto out;
                }
            }
            break;
        }
        if (slot < 0 && entry.filename[0] == 0xE5 && entry.attribute != 0x0F && !previous_lfn)
        {
            slot = pos;
        }
        previous_lfn = fat16_is_lfn(&entry);
    }
    if (res < 0)
    {
        goto out;
    }
    if (slot < 0)
    {
        res = -ENOSPC;
        goto out;
    }
    memset(&entry, 0, sizeof(entry));
    memset(entry.filename, ' ', sizeof(entry.filename));
    memset(entry.ext, ' ', sizeof(entry.ext));
    int base = 0;
    int ext = 0;
    int dot = 0;
    for (const char *p = path->part; *p; p++)
    {
        if (*p == '.')
        {
            dot = 1;
            continue;
        }
        char c = *p >= 'a' && *p <= 'z' ? *p - 'a' + 'A' : *p;
        if ((!dot && base >= 8) || (dot && ext >= 3))
        {
            res = -EINVARG;
            goto out;
        }
        if (dot)
        {
            entry.ext[ext++] = c;
        }
        else
        {
            entry.filename[base++] = c;
        }
    }
    struct fat_stamp now;
    fat16_now(&now);
    fat16_created(&entry, &now);
    entry.attribute |= FAT_FILE_ARCHIVED;
    result = fat16_new_fat_item_for_directory_item(disk, &entry);
    if (!result)
    {
        res = -ENOMEM;
        goto out;
    }
    result->entry_pos = slot;
    res = fat16_commit_item(disk, slot, &entry);
out:
    if (parent)
    {
        fat16_fat_item_free(parent);
    }
    if (res < 0)
    {
        if (result)
        {
            fat16_fat_item_free(result);
        }
        return ERR_PTR(res);
    }
    return result;
}

static int fat16_allocate(struct disk *disk, uint16_t *chain, int needed)
{
    struct fat_private *private = disk->fs_private;
    struct fat_header *h = &private->header.primary_header;
    if (needed > private->max_writable - 1)
    {
        return -ENOSPC;
    }
    uint16_t first[256];
    uint16_t second[256];
    int loaded = -1;
    int count = 0;
    for (int cluster = 2; count < needed && cluster <= private->max_writable; cluster++)
    {
        int sector = cluster / 256;
        if (sector != loaded)
        {
            int res = disk_read_block(disk, h->reserved_sectors + sector, 1, first);
            if (res < 0)
            {
                return res;
            }
            res = disk_read_block(disk, h->reserved_sectors + h->sectors_per_fat + sector, 1, second);
            if (res < 0)
            {
                return res;
            }
            loaded = sector;
        }
        if (!first[cluster % 256] && !second[cluster % 256])
        {
            chain[count++] = cluster;
        }
    }
    return count == needed ? 0 : -ENOSPC;
}

static int fat16_zero_clusters(struct disk *disk, uint16_t *chain, int count, int *changed)
{
    struct fat_private *private = disk->fs_private;
    int bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
    char zero[512];
    memset(zero, 0, sizeof(zero));
    for (int i = 0; i < count; i++)
    {
        int pos = fat16_cluster_to_sector(private, chain[i]) * disk->sector_size;
        for (int offset = 0; offset < bytes; offset += sizeof(zero))
        {
            int res = fat16_write_at(disk, pos + offset, zero, sizeof(zero));
            if (res < 0)
            {
                return res;
            }
            *changed = 1;
        }
    }
    return 0;
}

// The detached extension must be durable in both copies before attaching the old tail.
static int fat16_link_extension(struct disk *disk, uint16_t *chain, int count, int old_tail)
{
    for (int copy = 0; copy < 2; copy++)
    {
        for (int i = 0; i < count; i++)
        {
            int res = fat16_set_entry(disk, copy, chain[i], i + 1 < count ? chain[i + 1] : 0xFFFF);
            if (res < 0)
            {
                return res;
            }
        }
        int res = fat16_flush(disk);
        if (res < 0)
        {
            return res;
        }
    }
    if (old_tail)
    {
        for (int copy = 0; copy < 2; copy++)
        {
            int res = fat16_set_entry(disk, copy, old_tail, chain[0]);
            if (res < 0)
            {
                return res;
            }
            res = fat16_flush(disk);
            if (res < 0)
            {
                return res;
            }
        }
    }
    return 0;
}

struct fat_slot_reservation
{
    int pos[21];
    int count;
    int end_pos;             // next slot, or -1 at allocated end; publish a 0x00 here if consumed_end
    int consumed_end;
    int old_tail;
    int extra;
    uint16_t chain[2];
};

// Extended policy only, IF=0. No writes or allocations; no intervening mutation before extension/publication.
static int fat16_reserve_slots(struct disk *disk, int parent, int needed, struct fat_slot_reservation *out)
{
    if (!disk || !disk->fs_private || !out || needed < 1 || needed > 21)
    {
        return -EINVARG;
    }
    int res = fat16_prepare_write(disk);
    if (res < 0)
    {
        return res;
    }
    int slots = fat16_alias_slots(disk, parent);
    if (slots < 0)
    {
        return slots;
    }
    struct fat_private *private = disk->fs_private;
    struct fat_slot_reservation result;
    memset(&result, 0, sizeof(result));
    result.count = needed;
    result.end_pos = -1;
    struct fat_directory_cursor cursor;
    res = fat16_directory_start(disk, parent, &cursor);
    if (res < 0)
    {
        return res;
    }
    struct fat_directory_item item;
    int pos, run = 0, found = 0, ended = 0, previous_lfn = 0, orphan_tail = 0;
    while ((res = fat16_directory_next(&cursor, &item, &pos)) > 0)
    {
        if (parent && cursor.cluster > private->max_writable)
        {
            return -EIO;
        }
        int first = item.filename[0];
        int free = !first || first == 0xE5;
        if (ended && !free)
        {
            return -EIO;
        }
        if (!first)
        {
            ended = 1;
            orphan_tail |= previous_lfn;
        }
        if (found && result.end_pos < 0)
        {
            result.end_pos = pos;
        }
        if (!found)
        {
            if (free && !previous_lfn && !orphan_tail)
            {
                result.pos[run++] = pos;
                result.consumed_end |= ended;
                found = run == needed;
            }
            else
            {
                run = 0;
                result.consumed_end = 0;
            }
        }
        previous_lfn = fat16_is_lfn(&item);
    }
    if (res < 0)
    {
        return res;
    }
    if (!found)
    {
        // Do not append immediately after an orphan LFN, or skip its 0x00 tail to hide a new name.
        if (orphan_tail || previous_lfn)
        {
            return -EIO;
        }
        if (!parent)
        {
            return -ENOSPC;
        }
        int per_cluster = cursor.slots;
        result.extra = (needed - run + per_cluster - 1) / per_cluster;
        if (result.extra > 2 || slots + result.extra * per_cluster > 65536)
        {
            return -ENOSPC;
        }
        result.old_tail = cursor.cluster;
        res = fat16_allocate(disk, result.chain, result.extra);
        if (res < 0)
        {
            return res;
        }
        int available = result.extra * per_cluster;
        for (int i = 0; i < available && run < needed; i++)
        {
            int cluster = result.chain[i / per_cluster];
            int start = fat16_cluster_to_sector(private, cluster) * disk->sector_size;
            result.pos[run++] = start + (i % per_cluster) * 32;
            if (run == needed && i + 1 < available)
            {
                cluster = result.chain[(i + 1) / per_cluster];
                start = fat16_cluster_to_sector(private, cluster) * disk->sector_size;
                result.end_pos = start + ((i + 1) % per_cluster) * 32;
            }
        }
        result.consumed_end = 1;
    }
    *out = result;
    return 0;
}

// The reservation is only as good as the FAT it was made from: before the first write, the new clusters
// must still be free and the old tail must still end the chain. A FAT read that fails here stops later
// changes, like any other failed read of an extension.
static int fat16_check_reservation(struct disk *disk, struct fat_slot_reservation *slots)
{
    struct fat_private *private = disk->fs_private;
    if (slots->extra > 2 || !fat16_valid_cluster(disk, slots->old_tail))
    {
        return -EIO;
    }
    int value = 0;
    for (int i = 0; i < slots->extra && value >= 0; i++)
    {
        if (!fat16_valid_cluster(disk, slots->chain[i]) || slots->chain[i] > private->max_writable)
        {
            return -EIO;
        }
        value = fat16_get_fat_entry(disk, slots->chain[i]);
        if (value > 0)
        {
            return -EIO;
        }
    }
    if (value >= 0)
    {
        value = fat16_get_fat_entry(disk, slots->old_tail);
    }
    if (value < 0)
    {
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
        return -EIO;
    }
    return value >= RORTHOX_FAT16_EOC_START ? 0 : -EIO;
}

static int fat16_extend_directory(struct disk *disk, struct fat_slot_reservation *slots)
{
    int res = fat16_prepare_write(disk);
    if (res < 0 || !slots->extra)
    {
        return res;
    }
    res = fat16_check_reservation(disk, slots);
    if (res < 0)
    {
        return res;
    }
    int changed = 0;
    res = fat16_zero_clusters(disk, slots->chain, slots->extra, &changed);
    if (res == 0)
    {
        res = fat16_flush(disk);
    }
    if (res == 0)
    {
        res = fat16_link_extension(disk, slots->chain, slots->extra, slots->old_tail);
    }
    if (res < 0 && changed)
    {
        struct fat_private *private = disk->fs_private;
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
        return -EIO;
    }
    return res;
}

// Writes the long-name records and a moved end mark (flushed); the short slot stays free.
static int fat16_stage_record(struct disk *disk, struct fat_slot_reservation *slots, uint8_t records[20][32])
{
    int count = slots->count - 1;
    struct fat_directory_item end;
    memset(&end, 0, sizeof(end));
    int marker = slots->consumed_end && slots->end_pos >= 0;
    int res;
    if (marker)
    {
        res = fat16_write_at(disk, slots->end_pos, &end, sizeof(end));
        if (res < 0)
        {
            return res;
        }
    }
    for (int i = 0; i < count; i++)
    {
        res = fat16_write_at(disk, slots->pos[i], records[i], 32);
        if (res < 0)
        {
            return res;
        }
    }
    if (count || marker)
    {
        res = fat16_flush(disk);
        if (res < 0)
        {
            return res;
        }
        if (marker)
        {
            fat16_publish(disk, slots->end_pos, &end);
        }
        for (int i = 0; i < count; i++)
        {
            fat16_publish(disk, slots->pos[i], (struct fat_directory_item *)records[i]);
        }
    }
    return 0;
}

// All storage and descriptors are reserved before this point. Publish the short entry last.
static int fat16_publish_record(struct disk *disk, struct fat_slot_reservation *slots,
                                uint8_t records[20][32], struct fat_directory_item *entry)
{
    int res = fat16_stage_record(disk, slots, records);
    if (res < 0)
    {
        return res;
    }
    return fat16_commit_item(disk, slots->pos[slots->count - 1], entry);
}

static struct fat_item *fat16_create_extended(struct disk *disk, struct path_part *path)
{
    struct fat_record parent_entry;
    int parent;
    int res = fat16_lookup_extended_core(disk, path, &parent, &parent_entry, 0, 1, 0);
    if (res < 0)
    {
        return ERR_PTR(res);
    }
    if (parent && (parent_entry.entry.attribute & FAT_FILE_READ_ONLY))
    {
        return ERR_PTR(-ERDONLY);
    }
    while (path->next)
    {
        path = path->next;
    }
    struct fat_directory_item entry;
    memset(&entry, 0, sizeof(entry));
    int count = 0;
    res = fat16_choose_alias(disk, parent, path->part, (uint8_t *)&entry, &count);
    if (res < 0)
    {
        return ERR_PTR(res);
    }
    uint8_t records[20][32];
    if (count)
    {
        res = vfat_lfn_encode(path->part, (uint8_t *)&entry, (uint8_t *)records, sizeof(records));
        if (res < 0)
        {
            return ERR_PTR(res);
        }
        if (res != count)
        {
            return ERR_PTR(-EIO);
        }
    }
    struct fat_stamp now;
    fat16_now(&now);
    fat16_created(&entry, &now);
    entry.attribute |= FAT_FILE_ARCHIVED;
    struct fat_item *item = fat16_new_fat_item_for_directory_item(disk, &entry);
    if (!item)
    {
        return ERR_PTR(-ENOMEM);
    }
    struct fat_slot_reservation slots;
    res = fat16_reserve_slots(disk, parent, count + 1, &slots);
    if (res < 0)
    {
        goto out;
    }
    item->entry_pos = slots.pos[count];
    res = fat16_extend_directory(disk, &slots);
    if (res == 0)
    {
        res = fat16_publish_record(disk, &slots, records, &entry);
    }
    if (res < 0)
    {
        struct fat_private *private = disk->fs_private;
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
    }
out:
    if (res < 0)
    {
        fat16_fat_item_free(item);
        return ERR_PTR(res);
    }
    return item;
}

// Tombstone one slot: only its first byte changes, and never to 0x00 (live slots may follow).
static int fat16_delete_slot(struct disk *disk, int pos)
{
    uint8_t mark = 0xE5;
    return fat16_write_at(disk, pos, &mark, sizeof(mark));
}

static void fat16_publish_deleted(struct disk *disk, int pos)
{
    struct fat_private *private = disk->fs_private;
    struct fat_directory *root = &private->root_directory;
    int offset = pos - root->sector_pos * disk->sector_size;
    if (offset >= 0 && offset < private->header.primary_header.root_dir_entries * 32 && offset % 32 == 0)
    {
        root->item[offset / 32].filename[0] = 0xE5;
    }
}

// Nothing is written. Refuses a damaged long-name set, a read-only record or parent and a busy record.
static int fat16_record_removable(struct disk *disk, struct fat_record *record, int parent,
                                  struct fat_record *parent_record)
{
    struct fat_private *private = disk->fs_private;
    if (record->lfn_present && (!record->lfn_valid || record->lfn_count < 1 || record->lfn_count > 20))
    {
        return -EIO;
    }
    if ((parent && (parent_record->entry.attribute & FAT_FILE_READ_ONLY)) ||
        (record->entry.attribute & FAT_FILE_READ_ONLY))
    {
        return -ERDONLY;
    }
    // Handles of every type opened on this record, by entry position.
    for (struct fat_file_descriptor *desc = private->descriptors; desc; desc = desc->next)
    {
        if (desc->item->entry_pos == record->pos)
        {
            return -EISTKN;
        }
    }
    return 0;
}

// IF=0, kernel addresses only; nothing is written. Finds the file (or, for rmdir, the directory) to
// remove and refuses the wrong type (a directory to unlink -EISDIR, a file to rmdir -ENOTDIR), a
// damaged long-name set, a read-only target or parent and a busy target.
static int fat16_removal_target(struct disk *disk, struct path_part *path, int directory,
                                struct fat_record *record, int *parent)
{
    struct fat_record parent_record;
    int res = fat16_lookup_extended_core(disk, path, parent, record, &parent_record, 0, 0);
    if (res < 0)
    {
        return res;
    }
    if (!(record->entry.attribute & FAT_FILE_SUBDIRECTORY) != !directory)
    {
        return directory ? -ENOTDIR : -EISDIR;
    }
    return fat16_record_removable(disk, record, *parent, &parent_record);
}

// `.` (dotdot 0) or `..` (dotdot 1) of a directory, pointing at <cluster> (0 = the root).
static int fat16_dot_record(struct fat_directory_item *item, int dotdot, int cluster)
{
    return memcmp(fat16_short_name(item), dotdot ? "..         " : ".          ", 11) == 0 &&
           (item->attribute & (FAT_FILE_SUBDIRECTORY | FAT_FILE_VOLUME_LABEL)) == FAT_FILE_SUBDIRECTORY &&
           !item->high_16_bits_first_cluster && item->low_16_bits_first_cluster == cluster;
}

// IF=0, kernel addresses only. Every slot of the directory's whole chain is read, also past a 0x00 end
// mark: only `.` (itself) and `..` (its parent, 0 for the root) in the first two slots, then deleted
// or free slots. Another live record is -ENOTEMPTY; bad dot records, an orphan long-name run or a live
// record behind a 0x00 end mark are -EIO. Nothing is written.
static int fat16_directory_empty(struct disk *disk, int cluster, int parent)
{
    int slots = fat16_alias_slots(disk, cluster);
    if (slots < 0)
    {
        return slots;
    }
    struct fat_directory_cursor cursor;
    int res = fat16_directory_start(disk, cluster, &cursor);
    if (res < 0)
    {
        return res;
    }
    int end = 0;
    int lfn = 0;
    for (int i = 0; i < slots; i++)
    {
        struct fat_directory_item item;
        int pos;
        res = fat16_directory_next(&cursor, &item, &pos);
        if (res <= 0)
        {
            // The directory was sized above; a shorter walk means the media changed in between.
            return res < 0 ? res : -EIO;
        }
        uint8_t *raw = (uint8_t *)&item;
        if (i < 2)
        {
            if (!fat16_dot_record(&item, i, i ? parent : cluster))
            {
                return -EIO;
            }
            continue;
        }
        if (!raw[0] || raw[0] == 0xE5)
        {
            if (lfn)
            {
                return -EIO;
            }
            end |= !raw[0];
            continue;
        }
        if (end)
        {
            return -EIO;
        }
        if ((item.attribute & 0x3F) == 0x0F)
        {
            lfn = 1;
            continue;
        }
        // A label or another dot record can't be a child here.
        return (item.attribute & FAT_FILE_VOLUME_LABEL) || raw[0] == '.' ? -EIO : -ENOTEMPTY;
    }
    return lfn ? -EIO : 0;
}

// The short record is marked deleted and flushed, then its long-name records (flushed).
static int fat16_unpublish_record(struct disk *disk, struct fat_record *record)
{
    int lfn_count = record->lfn_present ? record->lfn_count : 0;
    int res = fat16_delete_slot(disk, record->pos);
    if (res == 0)
    {
        res = fat16_flush(disk);
    }
    if (res < 0)
    {
        return res;
    }
    fat16_publish_deleted(disk, record->pos);
    for (int i = 0; i < lfn_count; i++)
    {
        res = fat16_delete_slot(disk, record->lfn_pos[i]);
        if (res < 0)
        {
            return res;
        }
    }
    if (lfn_count)
    {
        res = fat16_flush(disk);
        if (res < 0)
        {
            return res;
        }
        for (int i = 0; i < lfn_count; i++)
        {
            fat16_publish_deleted(disk, record->lfn_pos[i]);
        }
    }
    return 0;
}

// IF=0, kernel addresses only. The chain is collected before the first write. Then the short record
// and its long-name records are unpublished (each step flushed) before the chain is freed in FAT1 and
// FAT2: an interruption can leave orphan long-name records or lost clusters, never a live name
// pointing at freed clusters. No rollback; a failed write disables mutation.
static int fat16_remove_record(struct disk *disk, struct fat_record *record)
{
    struct fat_private *private = disk->fs_private;
    int res = fat16_prepare_write(disk);
    if (res < 0)
    {
        return res;
    }
    uint16_t *chain;
    int count;
    res = fat16_collect_chain(disk, &record->entry, &chain, &count);
    if (res < 0)
    {
        return res;
    }
    res = fat16_unpublish_record(disk, record);
    if (res < 0)
    {
        goto out;
    }
    for (int copy = 0; count && copy < 2; copy++)
    {
        for (int i = 0; i < count; i++)
        {
            res = fat16_set_entry(disk, copy, chain[i], 0);
            if (res < 0)
            {
                goto out;
            }
        }
        res = fat16_flush(disk);
        if (res < 0)
        {
            goto out;
        }
    }
out:
    if (res < 0)
    {
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
    }
    kfree(chain);
    return res;
}

// IF=0, kernel addresses only. Everything is checked before the first write (see fat16_remove_record).
static int fat16_unlink(struct disk *disk, struct path_part *path)
{
    struct fat_record record;
    int parent;
    int res = fat16_removal_target(disk, path, 0, &record, &parent);
    if (res < 0)
    {
        return res;
    }
    return fat16_remove_record(disk, &record);
}

// IF=0, kernel addresses only. Removes an empty directory like unlink removes a file, freeing its
// whole chain; the emptiness check reads every allocated slot before the first write.
static int fat16_rmdir(struct disk *disk, struct path_part *path)
{
    struct fat_record record;
    int parent;
    int res = fat16_removal_target(disk, path, 1, &record, &parent);
    if (res < 0)
    {
        return res;
    }
    res = fat16_directory_empty(disk, fat16_get_first_cluster(&record.entry), parent);
    if (res < 0)
    {
        return res;
    }
    return fat16_remove_record(disk, &record);
}

// IF=0, kernel addresses only. Renames or moves a file or a directory inside the volume; its chain never
// moves and no data is freed. Every check, the destination alias and its slots (and growth clusters) are
// settled before the first write; a directory may not move into its own subtree, judged by the clusters
// the destination path resolves to (never by walking `..`). Then the destination directory grows if it
// has to, the destination long-name records are written (flushed) with its short slot still free, the
// source short record and its long-name records are marked deleted (each step flushed), a directory
// moved to another parent gets its new `..` (flushed), and only then is the destination short record
// published. An interruption can leave orphan long-name records or a lost name with its chain, never
// two live names for one chain. No rollback; a failed write disables mutation.
static int fat16_rename(struct disk *disk, struct path_part *source, struct path_part *destination)
{
    struct fat_record record, parent_record, target_record, found;
    int parent, target, other;
    int res = fat16_lookup_extended_core(disk, source, &parent, &record, &parent_record, 0, 0);
    if (res < 0)
    {
        return res;
    }
    int directory = record.entry.attribute & FAT_FILE_SUBDIRECTORY;
    int cluster = directory ? fat16_get_first_cluster(&record.entry) : 0;
    res = fat16_lookup_extended_core(disk, destination, &target, &target_record, 0, 1, cluster);
    if (res < 0)
    {
        return res;
    }
    // Both names on one record: nothing changes, not even the spelling.
    res = fat16_lookup_extended(disk, destination, &other, &found);
    if (res != -ENOENT)
    {
        return res < 0 ? res : (found.pos == record.pos ? 0 : -EEXIST);
    }
    res = fat16_record_removable(disk, &record, parent, &parent_record);
    if (res == 0 && target && (target_record.entry.attribute & FAT_FILE_READ_ONLY))
    {
        res = -ERDONLY;
    }
    if (res == 0)
    {
        res = fat16_prepare_write(disk);
    }
    if (res < 0)
    {
        return res;
    }
    int dotdot = 0;
    if (directory)
    {
        // `.` and `..` must name the directory and its known parent before `..` is changed.
        struct fat_directory_cursor cursor;
        struct fat_directory_item dot;
        res = fat16_directory_start(disk, cluster, &cursor);
        for (int i = 0; res >= 0 && i < 2; i++)
        {
            res = fat16_directory_next(&cursor, &dot, &dotdot);
            if (res == 0 || (res > 0 && !fat16_dot_record(&dot, i, i ? parent : cluster)))
            {
                res = -EIO;
            }
        }
        if (res < 0)
        {
            return res;
        }
    }
    while (destination->next)
    {
        destination = destination->next;
    }
    struct fat_directory_item entry = record.entry;
    int count = 0;
    res = fat16_choose_alias(disk, target, destination->part, (uint8_t *)&entry, &count);
    if (res < 0)
    {
        return res;
    }
    entry.reserved = 0;
    // FAT has no change time: a rename keeps every time field
    if (!directory)
    {
        entry.attribute |= FAT_FILE_ARCHIVED;
    }
    uint8_t records[20][32];
    if (count)
    {
        res = vfat_lfn_encode(destination->part, (uint8_t *)&entry, (uint8_t *)records, sizeof(records));
        if (res < 0)
        {
            return res;
        }
        if (res != count)
        {
            return -EIO;
        }
    }
    struct fat_slot_reservation slots;
    res = fat16_reserve_slots(disk, target, count + 1, &slots);
    if (res < 0)
    {
        return res;
    }
    res = fat16_extend_directory(disk, &slots);
    if (res == 0)
    {
        res = fat16_stage_record(disk, &slots, records);
    }
    if (res == 0)
    {
        res = fat16_unpublish_record(disk, &record);
    }
    if (res == 0 && directory && target != parent)
    {
        uint16_t link = target;
        res = fat16_write_at(disk, dotdot + offsetof(struct fat_directory_item, low_16_bits_first_cluster),
                             &link, sizeof(link));
        if (res == 0)
        {
            res = fat16_flush(disk);
        }
    }
    if (res == 0)
    {
        res = fat16_commit_item(disk, slots.pos[count], &entry);
    }
    if (res < 0)
    {
        struct fat_private *private = disk->fs_private;
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
    }
    return res;
}

// IF=0, kernel addresses only. Every check, the alias, the parent's slots (and growth clusters) and the
// child cluster are settled before the first write. Then the child cluster is zeroed with its `.` and
// `..` records and flushed, its end-of-chain entry goes to FAT1 and FAT2 (each flushed), the parent
// grows if it has to, and only then is the parent record published (long-name records, short entry
// last). An interruption can leave a lost cluster or orphan long-name records, never a published
// directory without initialized storage. No rollback; a failed write disables mutation.
static int fat16_mkdir(struct disk *disk, struct path_part *path)
{
    struct fat_record record;
    int parent;
    int res = fat16_lookup_extended(disk, path, &parent, &record);
    if (res != -ENOENT)
    {
        return res < 0 ? res : -EEXIST;
    }
    res = fat16_lookup_extended_core(disk, path, &parent, &record, 0, 1, 0);
    if (res < 0)
    {
        return res;
    }
    if (parent && (record.entry.attribute & FAT_FILE_READ_ONLY))
    {
        return -ERDONLY;
    }
    while (path->next)
    {
        path = path->next;
    }
    struct fat_directory_item entry;
    memset(&entry, 0, sizeof(entry));
    int count = 0;
    res = fat16_choose_alias(disk, parent, path->part, (uint8_t *)&entry, &count);
    if (res < 0)
    {
        return res;
    }
    uint8_t records[20][32];
    if (count)
    {
        res = vfat_lfn_encode(path->part, (uint8_t *)&entry, (uint8_t *)records, sizeof(records));
        if (res < 0)
        {
            return res;
        }
        if (res != count)
        {
            return -EIO;
        }
    }
    entry.attribute = FAT_FILE_SUBDIRECTORY;
    // Before the dots copy it, so "." and ".." carry the directory's times
    struct fat_stamp now;
    fat16_now(&now);
    fat16_created(&entry, &now);
    struct fat_slot_reservation slots;
    res = fat16_reserve_slots(disk, parent, count + 1, &slots);
    if (res < 0)
    {
        return res;
    }
    // The growth clusters are still free in the FAT: take the first free cluster that isn't one of them.
    uint16_t candidates[3];
    res = fat16_allocate(disk, candidates, slots.extra + 1);
    if (res < 0)
    {
        return res;
    }
    int child = 0;
    for (int i = 0; !child && i <= slots.extra; i++)
    {
        if ((!slots.extra || candidates[i] != slots.chain[0]) && (slots.extra < 2 || candidates[i] != slots.chain[1]))
        {
            child = candidates[i];
        }
    }
    struct fat_private *private = disk->fs_private;
    struct fat_directory_item dots[2];
    memcpy(dots, &entry, sizeof(entry));
    memcpy(fat16_short_name(&dots[0]), ".          ", 11);
    dots[0].low_16_bits_first_cluster = child;
    dots[1] = dots[0];
    dots[1].filename[1] = '.';
    dots[1].low_16_bits_first_cluster = parent;
    entry.low_16_bits_first_cluster = child;
    uint16_t chain[1] = {child};
    int changed = 0;
    res = fat16_zero_clusters(disk, chain, 1, &changed);
    if (res == 0)
    {
        res = fat16_write_at(disk, fat16_cluster_to_sector(private, child) * disk->sector_size, dots, sizeof(dots));
    }
    if (res == 0)
    {
        res = fat16_flush(disk);
    }
    if (res == 0)
    {
        res = fat16_link_extension(disk, chain, 1, 0);
    }
    if (res == 0)
    {
        res = fat16_extend_directory(disk, &slots);
    }
    if (res == 0)
    {
        res = fat16_publish_record(disk, &slots, records, &entry);
    }
    if (res < 0 && changed)
    {
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
        return -EIO;
    }
    return res;
}

static int fat16_write_bytes(struct disk *disk, void *private_data, const void *in, uint32_t count)
{
    struct fat_file_descriptor *desc = private_data;
    struct fat_private *private = disk->fs_private;
    if (desc->mode == FILE_MODE_READ)
    {
        return -EBADF;
    }
    if (!count)
    {
        return 0;
    }
    int res = fat16_prepare_write(disk);
    if (res < 0)
    {
        return res;
    }
    struct fat_directory_item item = *desc->item->item;
    uint32_t start = desc->mode == FILE_MODE_APPEND ? item.filesize : desc->pos;
    if (start > item.filesize)
    {
        return -EINVARG;
    }
    if (start > INT_MAX || count > INT_MAX - start)
    {
        return -EFBIG;
    }
    uint32_t end = start + count;
    uint32_t size = end > item.filesize ? end : item.filesize;
    int bytes = private->header.primary_header.sectors_per_cluster * disk->sector_size;
    int needed = size / bytes + (size % bytes != 0);
    res = fat16_check_file_chain(disk, desc);
    if (res < 0)
    {
        return res;
    }
    int old_count = desc->chain_count;
    int old_tail = desc->chain_tail;
    if (needed > private->max_writable - 1)
    {
        return -ENOSPC;
    }
    int extra = needed - old_count;
    uint16_t *chain = 0;
    int changed = 0;
    if (extra)
    {
        chain = kzalloc(extra * sizeof(uint16_t));
        if (!chain)
        {
            return -ENOMEM;
        }
        res = fat16_allocate(disk, chain, extra);
        if (res < 0)
        {
            goto out;
        }
    }
    struct fat_file_cursor cursor = desc->cursor;
    int index = start / bytes;
    if (index < old_count)
    {
        int current = item.low_16_bits_first_cluster;
        int ahead = index;
        if (index == old_count - 1)
        {
            current = old_tail;
            ahead = 0;
        }
        else if (cursor.valid && cursor.index <= (uint32_t) index)
        {
            current = cursor.cluster;
            ahead -= cursor.index;
        }
        res = fat16_get_cluster_for_offset(disk, current, ahead * bytes);
        if (res < 0)
        {
            goto out;
        }
        cursor.cluster = res;
        cursor.index = index;
        cursor.valid = 1;
    }
    res = fat16_zero_clusters(disk, chain, extra, &changed);
    if (res < 0)
    {
        goto out;
    }
    uint32_t position = start;
    uint32_t left = count;
    while (left)
    {
        int offset = position % bytes;
        uint32_t part = bytes - offset;
        if (part > left)
        {
            part = left;
        }
        index = position / bytes;
        if (index >= old_count)
        {
            // chain is set whenever extra > 0; with extra == 0 the file already has the needed clusters,
            // so every index written is below old_count.
            // NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
            cursor.cluster = chain[index - old_count];
        }
        else if (cursor.index != (uint32_t) index)
        {
            res = fat16_get_fat_entry(disk, cursor.cluster);
            if (res < 0)
            {
                goto out;
            }
            if (!fat16_valid_cluster(disk, res) || res > private->max_writable)
            {
                res = -EIO;
                goto out;
            }
            cursor.cluster = res;
        }
        cursor.index = index;
        cursor.valid = 1;
        int pos = fat16_cluster_to_sector(private, cursor.cluster) * disk->sector_size + offset;
        res = fat16_write_at(disk, pos, in, part);
        if (res < 0)
        {
            goto out;
        }
        changed = 1;
        in = (const char *) in + part;
        position += part;
        left -= part;
    }
    res = fat16_flush(disk);
    if (res < 0)
    {
        goto out;
    }
    if (extra)
    {
        res = fat16_link_extension(disk, chain, extra, old_tail);
        if (res < 0)
        {
            goto out;
        }
    }
    if (!old_count)
    {
        item.low_16_bits_first_cluster = chain[0];
    }
    item.filesize = size;
    struct fat_stamp now;
    fat16_now(&now);
    fat16_modified(&item, &now);
    res = fat16_commit_item(disk, desc->item->entry_pos, &item);
    if (res == 0)
    {
        desc->pos = end;
        desc->cursor = cursor;
        desc->chain_count = needed;
        desc->chain_tail = extra ? chain[extra - 1] : old_tail;
        desc->chain_valid = 1;
        res = count;
    }
out:
    if (res < 0 && changed)
    {
        private->fat_cache_valid = 0;
        private->mutation_disabled = 1;
        res = -EIO;
    }
    kfree(chain);
    return res;
}

static int fat16_read_bytes(struct disk *disk, void *private, void *out, uint32_t count)
{
    struct fat_file_descriptor *desc = private;
    if (desc->mode != FILE_MODE_READ)
    {
        return -EBADF;
    }
    if (desc->item->type != FAT_ITEM_TYPE_FILE)
    {
        return -EINVARG;
    }
    struct fat_directory_item *item = desc->item->item;
    if (!count || desc->pos >= item->filesize)
    {
        return 0;
    }
    uint32_t left = item->filesize - desc->pos;
    if (count > left)
    {
        count = left;
    }
    if (desc->pos > INT_MAX || count > INT_MAX - desc->pos)
    {
        return -EIO;
    }
    int res = fat16_read_internal(disk, desc, count, out);
    if (res < 0)
    {
        return res;
    }
    desc->pos += count;
    return count;
}

static int fat16_seek_signed(void *private, int offset, FILE_SEEK_MODE whence)
{
    struct fat_file_descriptor *desc = private;
    if (desc->item->type != FAT_ITEM_TYPE_FILE)
    {
        return -EINVARG;
    }
    int64_t base;
    switch (whence)
    {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = desc->pos; break;
        case SEEK_END: base = desc->item->item->filesize; break;
        default: return -EINVARG;
    }
    int64_t pos = base + offset;
    if (pos < 0 || pos > INT_MAX || pos > desc->item->item->filesize)
    {
        return -EINVARG;
    }
    if (pos < desc->pos)
    {
        desc->cursor.valid = 0;
    }
    desc->pos = pos;
    return pos;
}

/*
Debug:
    1. add-symbol-file ../build/kernelfull.o 0x0100000
    2. target remote | qemu-system-i386 -hda ./os.bin -S -gdb srdio
    3. break fat16_resolve
    4. c
    5. next
    6. print *fat_private
    7. next
    8. print fat_private->header
    9. next
    10. next again. try pressing enter (??)
    11. print fat_private->root_directory
    12. next x 6 time until "return res"
    13. print res
    14. print disk->filesystem
    15. print *disk->filesystem

Resources:
    https://wiki.osdev.org/FAT
    http://www.brokenthorn.com/Resources/OSDev22.html
    http://www.maverick-os.dk/FileSystemFormats/FAT16_FileSystem.html
    https://teslabs.com/openplayer/docs/docs/specs/fat16_specs.pdf

Some more:
    File system development is kind of a branch of os development
*/