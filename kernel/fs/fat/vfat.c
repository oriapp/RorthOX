#include "vfat.h"
#include "status.h"
#include "memory/memory.h"
#include "string/string.h"

uint8_t vfat_checksum(const uint8_t alias[11])
{
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++)
    {
        sum = ((sum & 1) << 7) + (sum >> 1) + alias[i];
    }
    return sum;
}

int vfat_name_valid(const char *name)
{
    if (!name)
    {
        return 0;
    }
    int len = strnlen(name, 256);
    if (!len || len > 255 || name[0] == ' ' || name[len - 1] == ' ' || name[len - 1] == '.')
    {
        return 0;
    }
    for (int i = 0; i < len; i++)
    {
        unsigned char c = name[i];
        if (c < 0x20 || c > 0x7E)
        {
            return 0;
        }
        const char *bad = "\"*/:<>?\\|";
        for (int j = 0; bad[j]; j++)
        {
            if (c == (unsigned char)bad[j])
            {
                return 0;
            }
        }
    }
    return 1;
}

void vfat_lfn_reset(struct vfat_lfn *state)
{
    memset(state, 0, sizeof(*state));
}

// FAT long entries arrive in reverse order; only the first physical fragment may end the name.
void vfat_lfn_feed(struct vfat_lfn *state, const uint8_t entry[32])
{
    int ordinal = entry[0] & 0x3F;
    int last = entry[0] & 0x40;
    int started = state->started;
    if (last && !started)
    {
        state->next = ordinal;
        state->checksum = entry[13];
        state->valid = 1;
    }
    state->started = 1;
    if (!state->valid || (last && started) || (entry[0] & 0x80) || ordinal < 1 || ordinal > 20 ||
        ordinal != state->next || entry[11] != 0x0F || entry[12] || entry[26] || entry[27] ||
        entry[13] != state->checksum)
    {
        state->valid = 0;
        return;
    }
    static const uint8_t offsets[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    int ended = 0;
    for (int i = 0; i < 13; i++)
    {
        int offset = offsets[i];
        unsigned int c = entry[offset] | (entry[offset + 1] << 8);
        int index = (ordinal - 1) * 13 + i;
        if ((ended && c != 0xFFFF) || (!ended && !c && (!last || !i)) ||
            (!ended && c && (c < 0x20 || c > 0x7E || index >= 255)))
        {
            state->valid = 0;
            return;
        }
        if (!c)
        {
            ended = 1;
            state->length = index;
        }
        else if (!ended)
        {
            state->name[index] = c;
            if (last)
            {
                state->length = index + 1;
            }
        }
    }
    state->next--;
}

int vfat_lfn_finish(struct vfat_lfn *state, const uint8_t alias[11])
{
    if (!state->valid || state->next || state->checksum != vfat_checksum(alias))
    {
        return 0;
    }
    state->name[state->length] = 0;
    return vfat_name_valid(state->name);
}

void vfat_short_name(const uint8_t entry[32], char out[13])
{
    int n = 0;
    for (int field = 0; field < 2; field++)
    {
        int start = field ? 8 : 0;
        int end = field ? 11 : 8;
        while (end > start && entry[end - 1] == ' ')
        {
            end--;
        }
        if (field && end > start)
        {
            out[n++] = '.';
        }
        for (int i = start; i < end; i++)
        {
            unsigned char c = entry[i];
            if (c < 0x20 || c > 0x7E)
            {
                c = '?';
            }
            if ((entry[12] & (field ? 0x10 : 0x08)) && c >= 'A' && c <= 'Z')
            {
                c += 'a' - 'A';
            }
            out[n++] = c;
        }
    }
    out[n] = 0;
}

int vfat_short_match(const uint8_t entry[32], const char *name)
{
    // Paths are printable ASCII; raw OEM/control bytes cannot match, even when displayed as '?'.
    for (int i = 0; i < 11; i++)
    {
        if (entry[i] < 0x20 || entry[i] > 0x7E)
        {
            return 0;
        }
    }
    char alias[13];
    vfat_short_name(entry, alias);
    return istrncmp(alias, name, sizeof(alias)) == 0;
}

static unsigned char vfat_upper(unsigned char c)
{
    return c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c;
}

static unsigned char vfat_basis_char(unsigned char c)
{
    const char *mapped = "+,;=[]";
    for (int i = 0; mapped[i]; i++)
    {
        if (c == (unsigned char)mapped[i])
        {
            return '_';
        }
    }
    return vfat_upper(c);
}

int vfat_alias_basis(const char *name, struct vfat_alias *basis)
{
    if (!basis || !vfat_name_valid(name))
    {
        return -EINVARG;
    }
    memset(basis, 0, sizeof(*basis));
    int len = strlen(name), dot = len, seen = 0, dots = 0;
    for (int i = 0; i < len; i++)
    {
        if (name[i] == '.')
        {
            dots++;
            if (seen)
            {
                dot = i;
            }
        }
        else if (name[i] != ' ')
        {
            seen = 1;
        }
    }
    basis->direct = dot >= 1 && dot <= 8 && (dot == len || len - dot - 1 <= 3) &&
        dots == (dot != len);
    for (int i = 0; i < len; i++)
    {
        unsigned char c = name[i];
        if (c != vfat_upper(c))
        {
            basis->lfn = 1;
        }
        if (c == ' ' || (c != '.' && vfat_basis_char(c) != vfat_upper(c)))
        {
            basis->direct = 0;
        }
        if (c == ' ' || c == '.')
        {
            continue;
        }
        if (i < dot && basis->length < sizeof(basis->base))
        {
            basis->base[basis->length++] = vfat_basis_char(c);
        }
        else if (i > dot && basis->extension_length < sizeof(basis->extension))
        {
            basis->extension[basis->extension_length++] = vfat_basis_char(c);
        }
    }
    if (!basis->length)
    {
        return -EINVARG;
    }
    basis->lfn |= !basis->direct;
    return 0;
}

int vfat_alias_candidate(const struct vfat_alias *basis, uint32_t tail, uint8_t alias[11])
{
    if (!basis || !alias || !basis->length || basis->length > 8 || basis->extension_length > 3 ||
        tail > 999999 || (!tail && !basis->direct))
    {
        return -EINVARG;
    }
    char digits[6];
    int n = 0;
    for (uint32_t value = tail; value; value /= 10)
    {
        digits[n++] = '0' + value % 10;
    }
    int count = basis->length;
    if (tail && count > 7 - n)
    {
        count = 7 - n;
    }
    memset(alias, ' ', 11);
    memcpy(alias, (void *)basis->base, count);
    if (tail)
    {
        alias[count++] = '~';
        while (n)
        {
            alias[count++] = digits[--n];
        }
    }
    memcpy(alias + 8, (void *)basis->extension, basis->extension_length);
    return 0;
}

// Parse only a possible tail, then regenerate the whole spelling to reject lookalikes.
uint32_t vfat_alias_number(const struct vfat_alias *basis, const char *name)
{
    if (!basis || !name)
    {
        return 0;
    }
    int len = strnlen(name, 13), tilde = -1;
    if (len > 12)
    {
        return 0;
    }
    for (int i = 0; i < len && name[i] != '.'; i++)
    {
        if (name[i] == '~')
        {
            tilde = i;
        }
    }
    if (tilde < 1)
    {
        return 0;
    }
    uint32_t number = 0;
    for (int i = tilde + 1; i < len && name[i] != '.'; i++)
    {
        if (name[i] < '0' || name[i] > '9' || number > 99999)
        {
            return 0;
        }
        number = number * 10 + name[i] - '0';
    }
    uint8_t entry[32] = {0};
    if (!number || vfat_alias_candidate(basis, number, entry) < 0 || !vfat_short_match(entry, name))
    {
        return 0;
    }
    return number;
}

int vfat_lfn_encode(const char *name, const uint8_t alias[11], uint8_t *records, uint32_t capacity)
{
    if (!alias || !records || !vfat_name_valid(name))
    {
        return -EINVARG;
    }
    int len = strlen(name);
    uint32_t count = (len + 12) / 13;
    if (capacity < count * 32)
    {
        return -EINVARG;
    }
    static const uint8_t offsets[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    uint8_t checksum = vfat_checksum(alias);
    for (uint32_t i = 0; i < count; i++)
    {
        uint8_t *record = records + i * 32;
        int ordinal = count - i;
        memset(record, 0, 32);
        record[0] = ordinal | (i ? 0 : 0x40);
        record[11] = 0x0F;
        record[13] = checksum;
        for (int j = 0; j < 13; j++)
        {
            int index = (ordinal - 1) * 13 + j;
            uint16_t c = index < len ? (unsigned char)name[index] : index == len ? 0 : 0xFFFF;
            record[offsets[j]] = c;
            record[offsets[j] + 1] = c >> 8;
        }
    }
    return count;
}
