#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

static FILE *table, *resources;
static unsigned id = 100;
static bool index_found;
static const char *mime(const wchar_t *name)
{
    if (!wcscmp(name,L"LICENSE")) return "text/plain; charset=utf-8";
    if (!wcscmp(name,L"source.zip")) return "application/zip";
    const wchar_t *ext = wcsrchr(name, L'.');
    if (!ext) return NULL;
    static const struct { const wchar_t *ext; const char *type; } types[] = {
        {L".html","text/html; charset=utf-8"}, {L".js","text/javascript; charset=utf-8"},
        {L".mjs","text/javascript; charset=utf-8"}, {L".wasm","application/wasm"},
        {L".webmanifest","application/manifest+json"}, {L".json","application/json"},
        {L".css","text/css; charset=utf-8"}, {L".txt","text/plain; charset=utf-8"},
        {L".svg","image/svg+xml"}, {L".ico","image/x-icon"}, {L".png","image/png"},
        {L".jpg","image/jpeg"}, {L".jpeg","image/jpeg"}, {L".webp","image/webp"},
        {L".avif","image/avif"}, {L".woff","font/woff"}, {L".woff2","font/woff2"},
        {L".ttf","font/ttf"}, {L".otf","font/otf"}, {L".data","application/octet-stream"},
        {L".bin","application/octet-stream"}
    };
    for (size_t i = 0; i < ARRAYSIZE(types); ++i)
        if (!_wcsicmp(ext, types[i].ext)) return types[i].type;
    return NULL;
}

static void emit(const wchar_t *path, const wchar_t *relative, const wchar_t *name)
{
    const char *type = mime(name);
    if (!type) return;
    if (id > 65535) exit(1);
    char file[16384], url[16384];
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, file, sizeof file, NULL, NULL) ||
        !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, relative, -1, url, sizeof url, NULL, NULL))
        exit(1);
    for (char *s=file; *s; ++s) if (*s == '\\') *s='/';
    if (!strcmp(url,"/index.html")) index_found = true;
    fprintf(resources,"%u RCDATA \"%s\"\n", id, file);
    fputs("{\"",table);
    for (const unsigned char *s = (const unsigned char *)url; *s; ++s) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
            (*s >= '0' && *s <= '9') || strchr("-._~/",*s)) fputc(*s,table);
        else fprintf(table,"%%%02X",*s);
    }
    fprintf(table,"\", \"%s\", %u},\n", type, id++);
}

static void visit(const wchar_t *path, const wchar_t *prefix, unsigned depth)
{
    if (depth > 24) exit(1);
    wchar_t child[4096], relative[4096];
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) exit(1);
    if (FAILED(StringCchPrintfW(child, ARRAYSIZE(child), L"%ls\\*", path))) exit(1);
    WIN32_FIND_DATAW data;
    HANDLE scan = FindFirstFileW(child, &data);
    if (scan == INVALID_HANDLE_VALUE) exit(1);
    do {
        if (data.cFileName[0] == '.') continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            fwprintf(stderr,L"Linked asset rejected: %ls\n",data.cFileName);
            exit(1);
        }
        if (FAILED(StringCchPrintfW(child, ARRAYSIZE(child), L"%ls\\%ls",path,data.cFileName)) ||
            FAILED(StringCchPrintfW(relative, ARRAYSIZE(relative), L"%ls/%ls",prefix,data.cFileName))) exit(1);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) visit(child,relative,depth+1);
        else emit(child,relative,data.cFileName);
    } while (FindNextFileW(scan,&data));
    if (GetLastError() != ERROR_NO_MORE_FILES) exit(1);
    FindClose(scan);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2) return 1;
    table = fopen("assets.inc","wb");
    resources = fopen("site.rc","wb");
    if (!table || !resources) { perror("open resource table"); return 1; }
    visit(argv[1], L"", 0);
    if (!index_found || ferror(table) || ferror(resources) || fclose(table) || fclose(resources)) {
        fputs("Invalid web bundle or output failure\n",stderr);
        return 1;
    }
    return 0;
}
