#include "launcher.h"
#include <strsafe.h>

static DWORD WINAPI unlock(void *lock)
{
    Sleep(200);
    CloseHandle((HANDLE)lock);
    return 0;
}

int wmain(void)
{
    Profile a, b;
    if (!profile_create(&a) || !profile_create(&b) || !wcscmp(a.path,b.path)) return 1;
    wchar_t path[1280];
    if (FAILED(StringCchPrintfW(path, ARRAYSIZE(path), L"%ls\\Cache", a.path))) return 2;
    HANDLE lock = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    if (lock == INVALID_HANDLE_VALUE) return 3;
    HANDLE worker = CreateThread(NULL, 0, unlock, lock, 0, NULL);
    if (!worker) return 4;
    if (FAILED(StringCchPrintfW(path, ARRAYSIZE(path), L"%ls-moved", a.path))) return 5;
    if (MoveFileW(a.path, path) || !profile_clean(&a)) return 5;
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    if (GetFileAttributesW(a.path) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(b.path) == INVALID_FILE_ATTRIBUTES) return 6;
    if (!profile_clean(&b)) return 7;
    return GetFileAttributesW(b.path) == INVALID_FILE_ATTRIBUTES ? 0 : 8;
}
