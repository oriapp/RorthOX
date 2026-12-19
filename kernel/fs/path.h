#ifndef PATH_H
#define PATH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Resolves <in> against the current directory <cwd> (absolute and normal: "0:/" or "0:/a/b")
// into <out>. "<digit>:/..." is absolute, "/..." starts at the root of cwd's drive, anything
// else is cwd + "/" + in; "" is refused. Then, left to right, a "." component goes and ".."
// removes the one before it (".." at the root stays there). Nothing else changes: empty
// components, a trailing '/', case and every other byte are kept, for the path parsers to
// check. Returns 0, or -EINVARG (bad arguments, or a result that doesn't fit out_size with its
// NUL) with out an empty string. Pure: no heap, no globals, never writes past out_size.
int path_resolve(const char *cwd, const char *in, char *out, size_t out_size);

// 1 if <path> is absolute and normal: "<digit>:/" alone, or followed by components that are
// neither empty, "." nor "..", without a trailing '/'. The form every current directory has.
int path_is_normal(const char *path);

#ifdef __cplusplus
}
#endif

#endif // !PATH_H
