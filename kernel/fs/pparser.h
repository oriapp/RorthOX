#ifndef PATHPARSER_H
#define PATHPARSER_H

#ifdef __cplusplus
extern "C" {
#endif

#define RORTHOX_FS_PATH_MAX 260
#define RORTHOX_FS_COMPONENT_MAX 255
#define RORTHOX_FS_COMPONENTS_MAX 128

struct path_root
{
    int drive_no;
    struct path_part *first;
};

struct path_part
{
    const char *part;
    struct path_part *next;
};

// NULL for a path it refuses, ERR_PTR(-ENOMEM) when an allocation fails.
struct path_root *pathparser_parse(const char *path, const char *current_directory_path);
void pathparser_free(struct path_root *root);
// Kernel-address paths only; errors are encoded pointers. Root is allowed for listing only.
struct path_root *pathparser_parse_extended(const char *path, int allow_root);
void pathparser_free_extended(struct path_root *root);
// Parses the next component of *path and links it after last_part (NULL for the first one).
struct path_part *pathparser_parse_path_part(struct path_part *last_part, const char **path);

// 0:/text.txt
// 0:/test/text.txt

#ifdef __cplusplus
}
#endif

#endif // !PATHPARSER_H