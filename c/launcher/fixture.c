#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdbool.h>
#include <wchar.h>
#include <strsafe.h>
#include <winhttp.h>

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *profile = NULL, *url = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!wcsncmp(argv[i], L"--user-data-dir=", 16)) profile = argv[i]+16;
        if (!wcsncmp(argv[i], L"--app=", 6)) url = argv[i]+6;
    }
    if (!profile || !url || !wcsstr(profile, L"www-explorer-")) return 2;
    unsigned port;
    if (swscanf(url, L"http://127.0.0.1:%u/", &port) != 1 || port > 65535) return 3;
    wchar_t path[2048];
    if (FAILED(StringCchPrintfW(path, ARRAYSIZE(path), L"%ls\\Default", profile)) ||
        !CreateDirectoryW(path, NULL)) return 4;
    if (FAILED(StringCchCatW(path, ARRAYSIZE(path), L"\\Cache"))) return 5;
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 6;
    fputs("synthetic", f);
    fclose(f);
    HINTERNET session = WinHttpOpen(L"fixture", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
    HINTERNET server = WinHttpConnect(session, L"127.0.0.1", (INTERNET_PORT)port, 0);
    HINTERNET req = WinHttpOpenRequest(server, L"GET", L"/", NULL, NULL, NULL, 0);
    DWORD code = 0, len = sizeof code;
    if (!WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0) || !WinHttpReceiveResponse(req, NULL) ||
        !WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             NULL, &code, &len, NULL) || code != 200) return 7;
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(server);
    WinHttpCloseHandle(session);
    bool chrome = wcsstr(argv[0], L"chrome.exe") != NULL;
    wchar_t line[2048];
    if (FAILED(StringCchPrintfW(line, ARRAYSIZE(line), L"%ls|%ls|%u\n",
                                chrome ? L"chrome" : L"edge", profile, port))) return 8;
    char utf8[8192];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, (int)wcslen(line), utf8, sizeof utf8, NULL, NULL);
    f = _wfopen(L"runs.txt", L"ab");
    if (!f || bytes <= 0 || fwrite(utf8, 1, bytes, f) != (size_t)bytes || fclose(f)) return 8;
    return chrome && _wgetenv(L"FAIL_CHROME") ? 9 : 0;
}
