#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdbool.h>
#include <wchar.h>
#include <strsafe.h>
#include <string.h>

static bool check_server(unsigned port)
{
    WSADATA data;
    if (WSAStartup(MAKEWORD(2,2), &data)) return false;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in address = {.sin_family=AF_INET, .sin_port=htons((u_short)port)};
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    DWORD timeout = 4000;
    char request[128], status[12];
    int n = snprintf(request, sizeof request, "GET / HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port);
    bool ok = fd!=INVALID_SOCKET && n>0 && n<(int)sizeof request &&
        !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout) &&
        !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof timeout) &&
        !connect(fd, (struct sockaddr *)&address, sizeof address) && send(fd,request,n,0)==n;
    for (int got=0; ok && got<(int)sizeof status;) {
        int bytes=recv(fd,status+got,(int)sizeof status-got,0);
        ok=bytes>0;
        got+=bytes;
    }
    closesocket(fd);
    WSACleanup();
    return ok && !memcmp(status,"HTTP/1.1 200",sizeof status);
}

int wmain(int argc, wchar_t **argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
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
    if (!check_server(port)) return 7;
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
