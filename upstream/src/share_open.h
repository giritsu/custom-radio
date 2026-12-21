/* share_open.h  --  opens a music file for reading so that Windows can still delete or move it.
 *
 * A file opened the usual way (_wfopen) can't be deleted while it's open, so the song that plays
 * couldn't be deleted (Windows: "file in use"). Opened like this it can: the song plays on to its end
 * and the file is gone when it's closed. C and C++. */
#pragma once

#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <errno.h>
#include <wchar.h>

static __inline FILE* fm_wfopen_shared(const wchar_t* path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
    if (fd == -1) { CloseHandle(h); return NULL; }
    FILE* f = _fdopen(fd, "rb");
    if (!f) _close(fd);   /* closes h too */
    return f;
}

/* Same shape as _wfopen_s: read modes use the sharing open, anything else the usual one. */
static __inline errno_t fm_wfopen_s(FILE** f, const wchar_t* path, const wchar_t* mode)
{
    if (mode && mode[0] == L'r' && !wcschr(mode, L'+')) {
        *f = fm_wfopen_shared(path);
        return *f ? 0 : ENOENT;
    }
    return _wfopen_s(f, path, mode);
}
