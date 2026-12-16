#include <emscripten.h>
EMSCRIPTEN_KEEPALIVE void echo(char *data, int length)
{
    emscripten_worker_respond(data, length);
}
