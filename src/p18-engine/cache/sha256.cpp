// By FIPS 180-4, section numbers from there. The host has the four sigma functions as instructions on four words at once
// (vshasigmaw, Power ISA 2.07B), so four messages of one length are done together, and one alone fills all four places.
#include "sha256.h"

namespace p18 {

using words = __vector unsigned int;
using bytes = __vector unsigned char;

// 4.2.2, 5.3.3: the first 32 bits of the fractions of the cube roots and square roots of the first primes.
struct constants {
    u32 k[64] = {}, start[8] = {};
    constexpr constants() {
        u32 n = 0;
        for (u32 p = 2; n < 64; p++) {
            bool prime = true;
            for (u32 d = 2; d * d <= p; d++)
                prime = prime && p % d;
            if (!prime)
                continue;
            using wide = unsigned __int128;
            u64 cube = 0, square = 0;                 // the roots times 2 to the 32
            for (u64 bit = u64{1} << 36; bit; bit >>= 1) {
                if (wide(cube | bit) * (cube | bit) * (cube | bit) <= wide(p) << 96)
                    cube |= bit;
                if (wide(square | bit) * (square | bit) <= wide(p) << 64)
                    square |= bit;
            }
            k[n] = u32(cube);
            if (n < 8)
                start[n] = u32(square);
            n++;
        }
    }
};
static constexpr constants constant;

static words all(u32 v) { return words{v, v, v, v}; }

// The next four words of a message, each a big-endian number.
static words four(const u8 *at) {
    bytes b;
    __builtin_memcpy(&b, at, sizeof b);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    b = __builtin_shufflevector(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
#endif
    return words(b);
}

static words large_0(words v) { return __builtin_altivec_crypto_vshasigmaw(v, 1, 0); }       // 4.1.2
static words large_1(words v) { return __builtin_altivec_crypto_vshasigmaw(v, 1, 15); }
static words small_0(words v) { return __builtin_altivec_crypto_vshasigmaw(v, 0, 0); }
static words small_1(words v) { return __builtin_altivec_crypto_vshasigmaw(v, 0, 15); }

// 6.2.2 on `count` blocks of each of the four messages.
static void blocks(words (&state)[8], const u8 *const (&from)[4], u64 count) {
    for (u64 at = 0; count--; at += 64) {
        words w[16];
        for (u32 n = 0; n < 16; n += 4) {             // the words of a message lie side by side, here they go into a column
            words a = four(from[0] + at + 4 * n), b = four(from[1] + at + 4 * n), c = four(from[2] + at + 4 * n), d = four(from[3] + at + 4 * n);
            words ab = __builtin_shufflevector(a, b, 0, 4, 1, 5), cd = __builtin_shufflevector(c, d, 0, 4, 1, 5);
            w[n] = __builtin_shufflevector(ab, cd, 0, 1, 4, 5), w[n + 1] = __builtin_shufflevector(ab, cd, 2, 3, 6, 7);
            ab = __builtin_shufflevector(a, b, 2, 6, 3, 7), cd = __builtin_shufflevector(c, d, 2, 6, 3, 7);
            w[n + 2] = __builtin_shufflevector(ab, cd, 0, 1, 4, 5), w[n + 3] = __builtin_shufflevector(ab, cd, 2, 3, 6, 7);
        }
        words a = state[0], b = state[1], c = state[2], d = state[3], e = state[4], f = state[5], g = state[6], h = state[7];
        for (u32 t = 0; t < 64; t++) {
            words &next = w[t % 16];
            if (t >= 16)
                next += small_1(w[(t - 2) % 16]) + w[(t - 7) % 16] + small_0(w[(t - 15) % 16]);
            const words t1 = h + large_1(e) + ((e & f) | (~e & g)) + all(constant.k[t]) + next;
            const words t2 = large_0(a) + ((a & b) | (c & (a ^ b)));
            h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        state[0] += a, state[1] += b, state[2] += c, state[3] += d, state[4] += e, state[5] += f, state[6] += g, state[7] += h;
    }
}

static void begin(words (&state)[8]) {
    for (u32 k = 0; k < 8; k++)
        state[k] = all(constant.start[k]);
}

static sha256 result(const words (&state)[8], u32 message) {
    sha256 s;
    for (u32 k = 0; k < 32; k++)
        s.byte[k] = u8(state[k / 4][message] >> (24 - 8 * (k % 4)));
    return s;
}

// 5.1.1: what is left of the messages, less than a block of each, and the end.
static void finish(words (&state)[8], const u8 *const (&rest)[4], u64 size) {
    u8 end[4][128] = {};
    const u64 left = size % 64, whole = left < 56 ? 64 : 128;
    for (u32 m = 0; m < 4; m++) {
        for (u64 k = 0; k < left; k++)
            end[m][k] = rest[m][k];
        end[m][left] = 0x80;
        for (u32 k = 0; k < 8; k++)
            end[m][whole - 1 - k] = u8(size * 8 >> 8 * k);
    }
    blocks(state, {end[0], end[1], end[2], end[3]}, whole / 64);
}

sha256 sum_of(const u8 *at, u64 size) {
    words state[8];
    begin(state);
    blocks(state, {at, at, at, at}, size / 64);
    at += size & -64ull;
    finish(state, {at, at, at, at}, size);
    return result(state, 0);
}

sha256 sum_of_pieces(const u8 *at, u64 size, u64 piece) {
    words outer[8];
    begin(outer);
    sha256 pair[2];                                   // a block of the outer message
    u64 sums = 0;
    auto add = [&](const sha256 &s) {
        pair[sums++ % 2] = s;
        const u8 *p = pair[0].byte;
        if (sums % 2 == 0)
            blocks(outer, {p, p, p, p}, 1);
    };
    for (; size >= 4 * piece; size -= 4 * piece, at += 4 * piece) {
        words state[8];
        begin(state);
        const u8 *const from[4] = {at, at + piece, at + 2 * piece, at + 3 * piece};
        blocks(state, from, piece / 64);
        const u64 done = piece & -64ull;
        finish(state, {from[0] + done, from[1] + done, from[2] + done, from[3] + done}, piece);
        for (u32 m = 0; m < 4; m++)
            add(result(state, m));
    }
    for (u64 now; size; size -= now, at += now) {
        now = size < piece ? size : piece;
        add(sum_of(at, now));
    }
    const u8 *p = pair[0].byte;
    finish(outer, {p, p, p, p}, sums * sizeof(sha256));
    return result(outer, 0);
}

}  // namespace p18
