/* share_open.h  --  wide native paths converted to UTF-8 for stdio on Linux.
 * POSIX permits unlinking or renaming an open file, so every decoder can use the same open.
 * C and C++. */
#pragma once

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static __inline char* fm__wide_to_utf8(const wchar_t* text)
{
    if (!text) { errno = EINVAL; return NULL; }
    const size_t count = wcslen(text);
    if (count > (SIZE_MAX - 1) / 4) { errno = ENOMEM; return NULL; }
    char* out = (char*)malloc(count * 4 + 1);
    if (!out) { errno = ENOMEM; return NULL; }
    size_t at = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t c = (uint32_t)text[i];
#if WCHAR_MAX <= 0xFFFF
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < count) {
            const uint32_t lo = (uint32_t)text[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
#endif
        if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
        if (c < 0x80) out[at++] = (char)c;
        else if (c < 0x800) {
            out[at++] = (char)(0xC0 | (c >> 6));
            out[at++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out[at++] = (char)(0xE0 | (c >> 12));
            out[at++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[at++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[at++] = (char)(0xF0 | (c >> 18));
            out[at++] = (char)(0x80 | ((c >> 12) & 0x3F));
            out[at++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[at++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[at] = '\0';
    return out;
}

static __inline FILE* fm_wfopen_shared(const wchar_t* path)
{
    char* native_path = fm__wide_to_utf8(path);
    if (!native_path) return NULL;
    FILE* f = fopen(native_path, "rb");
    const int error = errno;
    free(native_path);
    errno = error;
    return f;
}

/* Same shape as _wfopen_s; both narrow strings passed to fopen are UTF-8. */
static __inline int fm_wfopen_s(FILE** f, const wchar_t* path, const wchar_t* mode)
{
    if (!f) return EINVAL;
    *f = NULL;
    if (mode && mode[0] == L'r' && !wcschr(mode, L'+')) {
        *f = fm_wfopen_shared(path);
        return *f ? 0 : errno;
    }
    char* native_path = fm__wide_to_utf8(path);
    char* native_mode = fm__wide_to_utf8(mode);
    if (!native_path || !native_mode) {
        const int error = errno;
        free(native_path);
        free(native_mode);
        return error;
    }
    *f = fopen(native_path, native_mode);
    const int error = errno;
    free(native_path);
    free(native_mode);
    errno = error;
    return *f ? 0 : error;
}
