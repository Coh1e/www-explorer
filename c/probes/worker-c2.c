#include <stdio.h>
#include <emscripten.h>
#include <c2wasm.c>
int main(void)
{
    c2wasm_start();
    puts("C2 Worker initialized");
    return 0;
}
