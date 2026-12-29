#include "proof.h"
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct { uint32_t h[8]; uint64_t length; unsigned char block[64]; } sum;

static const uint32_t start[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
};
static const uint32_t k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t turn(uint32_t x, int n) { return x >> n | x << (32 - n); }

static void mix(sum *s)
{
    uint32_t w[64], v[8], a, b;
    int i;

    for (i = 0; i < 16; i++) w[i] = (uint32_t)s->block[4 * i] << 24 | s->block[4 * i + 1] << 16 | s->block[4 * i + 2] << 8 | s->block[4 * i + 3];
    for (; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7] + (turn(w[i - 15], 7) ^ turn(w[i - 15], 18) ^ w[i - 15] >> 3) + (turn(w[i - 2], 17) ^ turn(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(v, s->h, sizeof v);
    for (i = 0; i < 64; i++) {
        a = v[7] + (turn(v[4], 6) ^ turn(v[4], 11) ^ turn(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        b = (turn(v[0], 2) ^ turn(v[0], 13) ^ turn(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof *v);
        v[4] += a;
        v[0] = a + b;
    }
    for (i = 0; i < 8; i++) s->h[i] += v[i];
}

static void take(sum *s, const void *bytes, size_t length)
{
    const unsigned char *b = bytes;

    while (length--) {
        s->block[s->length++ % 64] = *b++;
        if (s->length % 64 == 0) mix(s);
    }
}

static void begin(sum *s) { memcpy(s->h, start, sizeof start); s->length = 0; }

static void end(sum *s, unsigned char result[32])
{
    uint64_t bits = s->length * 8;
    unsigned char last[8];
    int i;

    take(s, "\x80", 1);
    while (s->length % 64 != 56) take(s, "", 1);
    for (i = 0; i < 8; i++) last[i] = bits >> (56 - 8 * i);
    take(s, last, 8);
    for (i = 0; i < 32; i++) result[i] = s->h[i / 4] >> (24 - 8 * (i % 4));
}

void prove(const char *key, const char *head, const char *list, size_t length, char *proof)
{
    unsigned char pad[64] = { 0 }, result[32];
    sum s;
    int i;

    if (strlen(key) > sizeof pad) { begin(&s); take(&s, key, strlen(key)); end(&s, pad); }
    else memcpy(pad, key, strlen(key));
    for (i = 0; i < 64; i++) pad[i] ^= 0x36;
    begin(&s);
    take(&s, pad, sizeof pad);
    take(&s, head, strlen(head));
    if (length) take(&s, list, length);
    end(&s, result);
    for (i = 0; i < 64; i++) pad[i] ^= 0x36 ^ 0x5c;
    begin(&s);
    take(&s, pad, sizeof pad);
    take(&s, result, sizeof result);
    end(&s, result);
    for (i = 0; i < 32; i++) snprintf(proof + 2 * i, 3, "%02x", result[i]);
}

int isProof(const char *given, const char *right)
{
    int i, other = 0;

    if (strlen(given) != DIGITS) return 0;
    for (i = 0; i < DIGITS; i++) other |= given[i] ^ right[i];
    return other == 0;
}

int freshNumber(char number[33])
{
    unsigned char bytes[16];
    int f = open("/dev/urandom", O_RDONLY), i, well;

    if (f < 0) return 0;
    well = read(f, bytes, sizeof bytes) == sizeof bytes;
    close(f);
    for (i = 0; i < 16; i++) snprintf(number + 2 * i, 3, "%02x", bytes[i]);
    return well;
}
