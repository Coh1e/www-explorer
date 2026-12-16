#include "launcher.h"
#include <stdlib.h>
#include <string.h>

static const struct { const char *url, *mime; int id; } assets[] = {
#include "assets.inc"
};

typedef struct {
    SOCKET socket;
    ULONGLONG deadline;
    char input[16385], header[512];
    int used, offset, length;
    const char *data;
    DWORD remaining;
} Client;

static int parse(Client *c, const char *host, const char **mime, DWORD *size)
{
    char *line = strstr(c->input, "\r\n");
    if (!line) return 400;
    *line = 0;
    char *path = strchr(c->input, ' ');
    if (!path) return 400;
    *path++ = 0;
    char *version = strchr(path, ' ');
    if (!version || *path != '/') return 400;
    *version++ = 0;
    if (strcmp(version, "HTTP/1.1") && strcmp(version, "HTTP/1.0")) return 400;
    bool seen = false;
    for (line += 2; *line != '\r';) {
        char *next = strstr(line, "\r\n");
        if (!next) return 400;
        *next = 0;
        char *value = strchr(line, ':');
        if (!value || value == line || strcspn(line, " \t") < (size_t)(value-line)) return 400;
        *value++ = 0;
        if (!_stricmp(line, "Host")) {
            value += strspn(value, " \t");
            if (seen || strcmp(value, host)) return 400;
            seen = true;
        }
        line = next + 2;
    }
    if (!seen || line[1] != '\n') return 400;
    bool head = !strcmp(c->input, "HEAD");
    if (!head && strcmp(c->input, "GET")) return 405;
    path[strcspn(path, "?")] = 0;
    if (!strcmp(path, "/")) path = "/index.html";
    for (size_t i = 0; i < ARRAYSIZE(assets); ++i) {
        if (strcmp(assets[i].url, path)) continue;
        HRSRC resource = FindResourceW(NULL, MAKEINTRESOURCEW(assets[i].id), RT_RCDATA);
        if (!resource) return 500;
        *size = SizeofResource(NULL, resource);
        *mime = assets[i].mime;
        if (!head && *size) {
            c->data = LockResource(LoadResource(NULL, resource));
            if (!c->data) return 500;
            c->remaining = *size;
        }
        return 200;
    }
    return 404;
}

static bool receive_request(Client *c, const char *host)
{
    int n = recv(c->socket, c->input + c->used, 16384 - c->used, 0);
    if (n <= 0) return n < 0 && WSAGetLastError() == WSAEWOULDBLOCK;
    c->used += n;
    c->input[c->used] = 0;
    bool complete = strstr(c->input, "\r\n\r\n") != NULL;
    if (!complete && c->used < 16384) return true;
    const char *mime = "text/plain";
    DWORD size = 0;
    int code = complete ? parse(c, host, &mime, &size) : 400;
    const char *reason = code == 200 ? "OK" : code == 400 ? "Bad Request" :
        code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : "Internal Server Error";
    c->length = snprintf(c->header, sizeof c->header,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
        "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: no-referrer\r\n"
        "Cache-Control: no-cache\r\nConnection: close\r\n\r\n",
        code, reason, mime, code == 200 ? size : 0UL);
    return c->length > 0 && (size_t)c->length < sizeof c->header;
}

static bool transmit(Client *c)
{
    bool header = c->offset < c->length;
    int n = header ? send(c->socket, c->header + c->offset, c->length - c->offset, 0)
                   : send(c->socket, c->data, (int)min(c->remaining, 65536UL), 0);
    if (n <= 0) return n < 0 && WSAGetLastError() == WSAEWOULDBLOCK;
    if (header) c->offset += n;
    else { c->data += n; c->remaining -= n; }
    c->deadline = GetTickCount64() + 3000;
    return c->offset < c->length || c->remaining;
}

static DWORD WINAPI serve(void *arg)
{
    Server *s = arg;
    Client clients[16];
    int count = 0;
    while (WaitForSingleObject(s->stop, 0) == WAIT_TIMEOUT) {
        fd_set read_set, write_set;
        FD_ZERO(&read_set);
        FD_ZERO(&write_set);
        if (count < 16) FD_SET(s->listener, &read_set);
        for (int i = 0; i < count; ++i) {
            if (clients[i].length) FD_SET(clients[i].socket, &write_set);
            else FD_SET(clients[i].socket, &read_set);
        }
        struct timeval timeout = {0, 50000};
        if (select(0, &read_set, &write_set, NULL, &timeout) == SOCKET_ERROR) break;
        for (int i = count - 1; i >= 0; --i) {
            Client *c = &clients[i];
            if (GetTickCount64() >= c->deadline ||
                (FD_ISSET(c->socket, &read_set) && !receive_request(c, s->host)) ||
                (FD_ISSET(c->socket, &write_set) && !transmit(c))) {
                closesocket(c->socket);
                if (i != --count) *c = clients[count];
            }
        }
        if (FD_ISSET(s->listener, &read_set)) {
            SOCKET sock = accept(s->listener, NULL, NULL);
            if (sock != INVALID_SOCKET)
                clients[count++] = (Client){.socket=sock, .deadline=GetTickCount64()+3000};
        }
    }
    for (int i = 0; i < count; ++i) closesocket(clients[i].socket);
    return 0;
}

void server_stop(Server *s)
{
    if (s->thread) {
        SetEvent(s->stop);
        WaitForSingleObject(s->thread, INFINITE);
        CloseHandle(s->thread);
    }
    if (s->stop) CloseHandle(s->stop);
    if (s->listener != INVALID_SOCKET) closesocket(s->listener);
}

bool server_start(Server *s, unsigned short port)
{
    *s = (Server){.listener=socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    if (s->listener == INVALID_SOCKET) return false;
    struct sockaddr_in addr = {.sin_family=AF_INET, .sin_port=htons(port)};
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof addr;
    u_long nonblocking = 1;
    BOOL exclusive = TRUE;
    if (setsockopt(s->listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&exclusive, sizeof exclusive) ||
        bind(s->listener, (struct sockaddr *)&addr, len) ||
        getsockname(s->listener, (struct sockaddr *)&addr, &len) ||
        ioctlsocket(s->listener, FIONBIO, &nonblocking) || listen(s->listener, SOMAXCONN)) goto fail;
    s->port = ntohs(addr.sin_port);
    snprintf(s->host, sizeof s->host, "127.0.0.1:%u", s->port);
    s->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!s->stop) goto fail;
    s->thread = CreateThread(NULL, 0, serve, s, 0, NULL);
    if (s->thread) return true;
fail:
    server_stop(s);
    return false;
}
