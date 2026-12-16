#ifndef EXPLORER_LAUNCHER_H
#define EXPLORER_LAUNCHER_H
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>

typedef struct {
    SOCKET listener;
    char host[32];
    unsigned port;
    HANDLE stop, thread;
} Server;

typedef struct {
    wchar_t path[1024];
    HANDLE guard;
} Profile;

bool server_start(Server *s, unsigned short port);
void server_stop(Server *s);
bool profile_create(Profile *profile);
bool profile_clean(Profile *profile);
#endif
