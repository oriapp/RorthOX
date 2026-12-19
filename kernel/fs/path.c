#include "path.h"
#include "status.h"

// The text after "<digit>:/" that is resolved: <a>, then a '/' and <b> when there is a <b>.
struct path_body
{
    const char *a;
    size_t a_length;
    const char *b;
    size_t b_length;
};

static size_t path_length(const char *s)
{
    size_t n = 0;
    while (s[n])
    {
        n++;
    }
    return n;
}

static int path_has_drive(const char *s)
{
    return s[0] >= '0' && s[0] <= '9' && s[1] == ':' && s[2] == '/';
}

static size_t path_body_length(const struct path_body *body)
{
    return body->b ? body->a_length + 1 + body->b_length : body->a_length;
}

static char path_body_at(const struct path_body *body, size_t i)
{
    if (i < body->a_length || !body->b)
    {
        return body->a[i];
    }
    if (i == body->a_length)
    {
        return '/';
    }
    return body->b[i - body->a_length - 1];
}

// Walks the components from the last to the first: a ".." drops the nearest component before it
// that is kept, which gives the same result as the left-to-right rule (".." at the root drops
// nothing) without a stack. Returns the length of the kept components joined with '/', and with
// <out> also writes them into out[0..length), back to front.
static size_t path_join_kept(const struct path_body *body, char *out, size_t length)
{
    size_t written = 0;
    size_t skip = 0;
    int kept = 0;
    size_t end = path_body_length(body);
    for (;;)
    {
        size_t start = end;
        while (start > 0 && path_body_at(body, start - 1) != '/')
        {
            start--;
        }
        size_t n = end - start;
        if (n == 1 && path_body_at(body, start) == '.')
        {
            // "." stays where it is
        }
        else if (n == 2 && path_body_at(body, start) == '.' && path_body_at(body, start + 1) == '.')
        {
            skip++;
        }
        else if (skip)
        {
            skip--;
        }
        else
        {
            if (kept)
            {
                written++;
                if (out)
                {
                    out[length - written] = '/';
                }
            }
            for (size_t i = n; i > 0; i--)
            {
                written++;
                if (out)
                {
                    out[length - written] = path_body_at(body, start + i - 1);
                }
            }
            kept = 1;
        }
        if (start == 0)
        {
            break;
        }
        end = start - 1;
    }
    return written;
}

// 1 when the last component is "." or "..": the result then names a directory and keeps a '/'.
static int path_ends_in_dot(const struct path_body *body)
{
    size_t end = path_body_length(body);
    size_t start = end;
    while (start > 0 && path_body_at(body, start - 1) != '/')
    {
        start--;
    }
    size_t n = end - start;
    return (n == 1 || n == 2) && path_body_at(body, start) == '.' && path_body_at(body, end - 1) == '.';
}

int path_resolve(const char *cwd, const char *in, char *out, size_t out_size)
{
    if (!out || !out_size)
    {
        return -EINVARG;
    }
    out[0] = 0;
    if (!cwd || !in || !in[0] || !path_has_drive(cwd))
    {
        return -EINVARG;
    }

    struct path_body body = {0};
    char drive = cwd[0];
    if (path_has_drive(in))
    {
        drive = in[0];
        body.a = in + 3;
        body.a_length = path_length(body.a);
    }
    else if (in[0] == '/')
    {
        body.a = in + 1;
        body.a_length = path_length(body.a);
    }
    else
    {
        // The root has nothing after "0:/" to join to.
        body.a = cwd + 3;
        body.a_length = path_length(body.a);
        if (body.a_length)
        {
            body.b = in;
            body.b_length = path_length(in);
        }
        else
        {
            body.a = in;
            body.a_length = path_length(in);
        }
    }

    size_t length = path_join_kept(&body, 0, 0);
    // "a/." is "a/": the trailing '/' stays for the directory check (never after the root).
    size_t slash = length && path_ends_in_dot(&body);
    // "0:/", the components, the '/' and the NUL
    if (out_size < 4 || length + slash > out_size - 4)
    {
        return -EINVARG;
    }
    out[0] = drive;
    out[1] = ':';
    out[2] = '/';
    path_join_kept(&body, out + 3, length);
    if (slash)
    {
        out[3 + length] = '/';
    }
    out[3 + length + slash] = 0;
    return 0;
}

int path_is_normal(const char *path)
{
    if (!path || !path_has_drive(path))
    {
        return 0;
    }
    if (!path[3])
    {
        return 1;
    }
    size_t start = 3;
    for (size_t i = 3;; i++)
    {
        if (path[i] != '/' && path[i])
        {
            continue;
        }
        size_t n = i - start;
        if (n == 0 || (n == 1 && path[start] == '.') || (n == 2 && path[start] == '.' && path[start + 1] == '.'))
        {
            return 0;
        }
        if (!path[i])
        {
            return 1;
        }
        start = i + 1;
    }
}

int path_cut_slash(char *path)
{
    if (!path || !path_has_drive(path))
    {
        return 0;
    }
    size_t length = path_length(path);
    if (length <= 3 || path[length - 1] != '/' || path[length - 2] == '/')
    {
        return 0;
    }
    path[length - 1] = 0;
    return 1;
}
