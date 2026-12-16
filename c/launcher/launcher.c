#include "launcher.h"
#include <strsafe.h>

static bool diagnostics;
static void report(const char *step, DWORD code)
{
    if (diagnostics) { printf("%s %lu\n", step, code); fflush(stdout); }
}

typedef struct { DWORD pid; bool visible; } WindowSearch;

static BOOL CALLBACK visit(HWND window, LPARAM data)
{
    WindowSearch *search = (WindowSearch *)data;
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner == search->pid && IsWindowVisible(window)) search->visible = true;
    return TRUE;
}

static int watch(PROCESS_INFORMATION *pi)
{
    bool opened = false;
    ULONGLONG last = 0;
    for (;;) {
        DWORD wait = WaitForSingleObject(pi->hProcess, 200);
        if (wait == WAIT_OBJECT_0) {
            DWORD status;
            if (!GetExitCodeProcess(pi->hProcess, &status)) return -1;
            report("browser exit", status);
            return opened || !status ? 0 : 1;
        }
        if (wait != WAIT_TIMEOUT) return -1;
        WindowSearch search = {pi->dwProcessId, false};
        if (!EnumWindows(visit, (LPARAM)&search)) { last = 0; continue; }
        if (search.visible) { opened = true; last = GetTickCount64(); }
        else if (opened) {
            if (!last) last = GetTickCount64();
            if (GetTickCount64() - last >= 3000) {
                TerminateProcess(pi->hProcess, 0);
                return WaitForSingleObject(pi->hProcess, INFINITE) == WAIT_OBJECT_0 ? 0 : -1;
            }
        }
    }
}

static int launch(const wchar_t *exe)
{
    Server server;
    if (!server_start(&server, 0)) { report("server", WSAGetLastError()); return -1; }
    Profile profile;
    if (!profile_create(&profile)) { report("profile", GetLastError()); server_stop(&server); return -1; }
    wchar_t args[4096];
    STARTUPINFOW startup = {.cb = sizeof startup};
    PROCESS_INFORMATION process;
    int result = 1;
    if (SUCCEEDED(StringCchPrintfW(args, ARRAYSIZE(args),
        L"\"%ls\" \"--user-data-dir=%ls\" --app=http://127.0.0.1:%u/ --no-first-run "
        L"--no-default-browser-check --disable-background-mode --disable-background-networking "
        L"--disable-sync --disable-extensions", exe, profile.path + 4, server.port)) &&
        CreateProcessW(exe, args, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) {
        if (diagnostics) {
            wchar_t path[2048];
            DWORD count = ARRAYSIZE(path);
            report("browser path matches", QueryFullProcessImageNameW(process.hProcess,0,path,&count) &&
                !_wcsicmp(path,exe));
        }
        report("browser started", process.dwProcessId);
        CloseHandle(process.hThread);
        result = watch(&process);
        CloseHandle(process.hProcess);
    } else report("launch", GetLastError());
    server_stop(&server);
    if (result < 0) { CloseHandle(profile.guard); return -1; }
    if (!profile_clean(&profile)) { report("cleanup", GetLastError()); return -1; }
    return result;
}

static int app(void)
{
    const wchar_t *roots[] = {L"ProgramFiles", L"ProgramFiles(x86)", L"LOCALAPPDATA"};
    const wchar_t *apps[] = {
        L"Google\\Chrome\\Application\\chrome.exe",
        L"Microsoft\\Edge\\Application\\msedge.exe"
    };
    for (size_t i = 0; i < ARRAYSIZE(apps); ++i) {
        wchar_t tried[ARRAYSIZE(roots)][1024];
        size_t count = 0;
        // Windows may restore ProgramFiles from machine settings at startup.
        // A diagnostic run must never fall back to an installed browser.
        size_t root_count = diagnostics ? 1 : ARRAYSIZE(roots);
        for (size_t j = 0; j < root_count; ++j) {
            wchar_t root[1024], exe[1280];
            const wchar_t *variable = diagnostics ? L"WWW_EXPLORER_FIXTURE_ROOT" : roots[j];
            DWORD n = GetEnvironmentVariableW(variable, root, ARRAYSIZE(root));
            if (n < 3 || n >= ARRAYSIZE(root) || root[1] != L':' || root[2] != L'\\') continue;
            size_t k = 0;
            while (k < count && _wcsicmp(tried[k], root)) ++k;
            if (k < count) continue;
            wcscpy(tried[count++], root);
            if (FAILED(StringCchPrintfW(exe, ARRAYSIZE(exe), L"%ls\\%ls", root, apps[i]))) continue;
            DWORD flags = GetFileAttributesW(exe);
            if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_DIRECTORY)) continue;
            int result = launch(exe);
            if (result <= 0) return result;
        }
    }
    return 1;
}

static int serve(int argc, wchar_t **argv)
{
    if (argc > 3 || wcscmp(argv[1], L"--serve")) return 1;
    unsigned port = 0;
    if (argc == 3) {
        if (!*argv[2]) return 1;
        for (const wchar_t *p = argv[2]; *p; ++p) {
            if (*p < L'0' || *p > L'9') return 1;
            port = port * 10 + *p - L'0';
            if (port > 65535) return 1;
        }
    }
    Server s;
    if (!server_start(&s, (unsigned short)port)) return 1;
    printf("http://%s/\n", s.host);
    fflush(stdout);
    WaitForSingleObject(s.thread, INFINITE);
    server_stop(&s);
    return 1;
}

int wmain(int argc, wchar_t **argv)
{
    WSADATA data;
    if (WSAStartup(MAKEWORD(2,2), &data)) return 1;
    diagnostics = argc == 2 && !wcscmp(argv[1], L"--check-launch");
    if (diagnostics) SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    int result = argc == 1 || diagnostics ? app() : serve(argc, argv);
    WSACleanup();
    if (result && argc == 1)
        MessageBoxW(NULL, result == 1 ? L"无法启动 Chrome 或 Edge。" :
            L"本地服务或临时浏览器环境出错。请检查临时目录。", L"www-explorer", MB_ICONERROR);
    return result ? 1 : 0;
}
