#ifndef FAT16_H
#define FAT16_H
#include "fs/file.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

const struct filesystem *fat16_init(void);

// Internal to fat16.c; declared here because the tests find them by name.
struct fat_directory;
struct fat_directory_item;
struct fat_item;
struct fat_directory_item *fat_16_clone_directory_item(struct fat_directory_item *item, size_t size);
struct fat_directory *fat16_load_fat_directory(struct disk *disk, struct fat_directory_item *item);
struct fat_item *fat16_new_fat_item_for_directory_item(struct disk *disk, struct fat_directory_item *item);
struct fat_item *fat16_get_directory_entry(struct disk *disk, struct path_part *path);

#ifdef __cplusplus
}
#endif

#endif // !FAT16_H