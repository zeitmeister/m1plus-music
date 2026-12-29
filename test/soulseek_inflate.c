/* Runs slsk_inflate over cases from standard input (test/soulseek.py): each is cap, length (32-bit little-endian) and the data; the answer is the length (0xffffffff: refused) and the bytes. */
#include "../soulseek/slsk.h"

#include <stdio.h>
#include <stdlib.h>

int main(void) {
    uint32_t h[2];
    while (fread(h, 4, 2, stdin) == 2) {
        uint8_t *in = malloc(h[1] ? h[1] : 1); /* its own block, so that a read past the end is seen */
        size_t n = 0;
        if (fread(in, 1, h[1], stdin) != h[1]) return 1;
        uint8_t *out = slsk_inflate(in, h[1], h[0], &n);
        uint32_t len = out ? (uint32_t)n : 0xffffffffu;
        fwrite(&len, 4, 1, stdout);
        if (out) fwrite(out, 1, n, stdout);
        free(out), free(in);
    }
    return 0;
}
