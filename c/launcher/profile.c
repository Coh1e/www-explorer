#include "launcher.h"
#include <bcrypt.h>
#include <strsafe.h>
#include <stdlib.h>

static HANDLE open_entry(const wchar_t *path)
{
    return CreateFileW(path, FILE_READ_ATTRIBUTES | DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static bool attributes(HANDLE file, DWORD *flags)
{
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) return false;
    *flags = info.dwFileAttributes;
    return true;
}

bool profile_create(Profile *p)
{
    wchar_t temp[768];
    DWORD length = GetTempPathW(ARRAYSIZE(temp), temp);
    if (!length || length >= ARRAYSIZE(temp) || temp[1] != L':' || temp[2] != L'\\') return false;
    ULONG random[4];
    if (BCryptGenRandom(NULL, (PUCHAR)random, sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        return false;
    if (FAILED(StringCchPrintfW(p->path, ARRAYSIZE(p->path),
        L"\\\\?\\%lswww-explorer-%08lx%08lx%08lx%08lx", temp,
        random[0], random[1], random[2], random[3]))) return false;
    if (!CreateDirectoryW(p->path, NULL)) return false;
    p->guard = open_entry(p->path);
    if (p->guard == INVALID_HANDLE_VALUE) return false;
    DWORD flags;
    if (!attributes(p->guard, &flags) || !(flags & FILE_ATTRIBUTE_DIRECTORY) ||
        (flags & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(p->guard);
        return false;
    }
    return true;
}

/* Hold every ancestor against renames. A junction is an entry, never a subtree. */
static bool dispose_entry(HANDLE file, const wchar_t *path, unsigned depth)
{
    DWORD flags;
    if (!attributes(file, &flags) || depth > 128) return false;
    if ((flags & FILE_ATTRIBUTE_DIRECTORY) && !(flags & FILE_ATTRIBUTE_REPARSE_POINT)) {
        size_t cap = wcslen(path) + MAX_PATH + 2;
        wchar_t *child = calloc(cap, sizeof *child);
        if (!child) return false;
        bool ok = SUCCEEDED(StringCchPrintfW(child, cap, L"%ls\\*", path));
        WIN32_FIND_DATAW item;
        HANDLE search = ok ? FindFirstFileW(child, &item) : INVALID_HANDLE_VALUE;
        if (search != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(item.cFileName, L".") || !wcscmp(item.cFileName, L"..")) continue;
                if (FAILED(StringCchPrintfW(child, cap, L"%ls\\%ls", path, item.cFileName))) {
                    ok = false;
                    break;
                }
                HANDLE next = open_entry(child);
                if (next == INVALID_HANDLE_VALUE) { ok = false; break; }
                ok = dispose_entry(next, child, depth + 1);
                CloseHandle(next);
                if (!ok) break;
            } while (FindNextFileW(search, &item));
            if (GetLastError() != ERROR_NO_MORE_FILES) ok = false;
            FindClose(search);
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) ok = false;
        free(child);
        if (!ok) return false;
    }
    FILE_DISPOSITION_INFO info = {TRUE};
    return SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof info) != 0;
}

bool profile_clean(Profile *p)
{
    ULONGLONG deadline = GetTickCount64() + 3000;
    bool ok;
    while (!(ok = dispose_entry(p->guard, p->path, 0)) && GetTickCount64() < deadline)
        Sleep(100);
    CloseHandle(p->guard);
    return ok;
}
