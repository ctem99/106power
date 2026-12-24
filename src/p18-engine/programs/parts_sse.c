/* Packed numbers, in parts (parts.h): SSE to SSE4.2, up to what the engine's CPUID names. */
#pragma GCC target("sse4.2")
#include <nmmintrin.h>

#include "parts.h"

static u8 one[1024] __attribute__((aligned(16))), two[1024] __attribute__((aligned(16)));

static void fill(void)
{
    for (int k = 0; k < 1024; k += 8)
        *(u64 *)(one + k) = random_number(), *(u64 *)(two + k) = random_number();
}

static u64 mixed_all(const void *at, long size)
{
    u64 sum = 0;
    for (const u64 *p = at; size > 0; size -= 8)
        sum = mixed(sum, *p++);
    return sum;
}

#define whole_at(p) (*(__m128i *)(void *)(p))
#define loose(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define put_loose(p, v) _mm_storeu_si128((__m128i *)(void *)(p), v)

/* four floats and two doubles at a time */

static u64 singles(u64 length)
{
    static float a[128] __attribute__((aligned(16))), b[128] __attribute__((aligned(16)));
    for (int k = 0; k < 128; k++)
        a[k] = (float)k * 0.5f, b[k] = (float)(200 - k) * 0.25f;
    while (length--)
        for (int round = 0; round < 4; round++)
            for (int k = 0; k < 128; k += 4) {
                __m128 x = _mm_load_ps(a + k), y = _mm_load_ps(b + k);
                x = _mm_sub_ps(_mm_mul_ps(x, _mm_set1_ps(0.75f)), _mm_mul_ps(y, _mm_set1_ps(0.25f)));
                _mm_store_ps(a + k, _mm_add_ps(x, y));
            }
    return mixed_all(a, sizeof a);
}

static u64 doubles(u64 length)
{
    static double a[64] __attribute__((aligned(16))), b[64] __attribute__((aligned(16)));
    for (int k = 0; k < 64; k++)
        a[k] = k * 0.5, b[k] = (200 - k) * 0.25;
    while (length--)
        for (int round = 0; round < 3; round++)
            for (int k = 0; k < 64; k += 2) {
                __m128d x = _mm_load_pd(a + k), y = _mm_loadu_pd(b + k);
                __m128d z = _mm_mul_pd(_mm_unpacklo_pd(x, y), _mm_set1_pd(0.5));
                _mm_store_pd(a + k, _mm_add_pd(_mm_mul_pd(z, _mm_set1_pd(0.25)), _mm_shuffle_pd(y, x, 1)));
            }
    return mixed_all(a, sizeof a);
}

/* floats compared, chosen by the outcome, limited; divided and rooted */

static u64 masks(u64 length)
{
    static float a[128] __attribute__((aligned(16)));
    for (int k = 0; k < 128; k++)
        a[k] = (float)(k - 64) * 0.5f;
    u64 sum = 0;
    while (length--)
        for (int round = 0; round < 3; round++)
            for (int k = 0; k < 128; k += 4) {
                __m128 x = _mm_load_ps(a + k), least = _mm_set1_ps(-20.0f);
                __m128 below = _mm_cmplt_ps(x, _mm_setzero_ps());
                x = _mm_or_ps(_mm_and_ps(below, _mm_max_ps(x, least)), _mm_andnot_ps(below, _mm_sub_ps(least, x)));
                sum += (u64)_mm_movemask_ps(below);
                _mm_store_ps(a + k, x);
            }
    return sum + mixed_all(a, sizeof a);
}

static u64 roots(u64 length)
{
    __m128 x = _mm_setr_ps(1, 2, 3, 4);
    __m128d y = _mm_setr_pd(5, 6);
    while (length--)
        for (int k = 0; k < 125; k++) {
            x = _mm_add_ps(_mm_div_ps(_mm_set1_ps(3.0f), _mm_add_ps(x, _mm_set1_ps(1.0f))), _mm_sqrt_ps(x));
            y = _mm_add_pd(_mm_div_pd(_mm_set1_pd(3.0), _mm_add_pd(y, _mm_set1_pd(1.0))), _mm_sqrt_pd(y));
        }
    union { __m128d d; u64 u[2]; } both = {_mm_add_pd(y, _mm_cvtps_pd(x))};
    return mixed(mixed(1, both.u[0]), both.u[1]);
}

/* whole numbers of 32 and 64 bits: added, multiplied, shifted */

static u64 whole(u64 length)
{
    fill();
    while (length--)
        for (int k = 0; k < 1024; k += 16) {
            __m128i x = whole_at(one + k), y = whole_at(two + k);
            __m128i p = _mm_mullo_epi32(x, y), q = _mm_mul_epu32(x, _mm_srli_epi64(y, 32));
            p = _mm_add_epi32(_mm_xor_si128(p, _mm_slli_epi32(x, 7)), _mm_srli_epi32(y, 25));
            whole_at(one + k) = _mm_add_epi64(_mm_sub_epi32(p, y), q);
        }
    return mixed_all(one, 1024);
}

/* pictures and sound: bytes and 16 bits with limits, sums of differences */

static u64 limits(u64 length)
{
    fill();
    __m128i sum = _mm_setzero_si128();
    while (length--)
        for (int k = 0; k < 1024; k += 16) {
            __m128i x = whole_at(one + k), y = whole_at(two + k), zero = _mm_setzero_si128();
            __m128i low = _mm_madd_epi16(_mm_unpacklo_epi8(x, zero), _mm_unpacklo_epi8(y, zero));
            __m128i high = _mm_mulhi_epi16(_mm_unpackhi_epi8(x, zero), _mm_unpackhi_epi8(y, zero));
            sum = _mm_add_epi64(sum, _mm_sad_epu8(x, y));
            whole_at(one + k) = _mm_avg_epu8(_mm_adds_epu8(x, y), _mm_packus_epi16(_mm_packs_epi32(low, low), high));
        }
    return mixed_all(one, 1024) ^ (u64)_mm_cvtsi128_si64(sum);
}

/* a byte looked for, 16 at a time, from places that are not aligned */

static u64 search(u64 length)
{
    fill();
    for (int k = 0; k < 1024; k++)
        one[k] |= 1;
    u64 sum = 0;
    while (length--)
        for (int from = 1; from < 4; from++) {
            u64 end = 900 + (length & 63);
            one[end] = 0;
            for (u64 k = (u64)from;; k += 16) {
                int found = _mm_movemask_epi8(_mm_cmpeq_epi8(loose(one + k), _mm_setzero_si128()));
                if (found) {
                    sum = mixed(sum, k + (u64)__builtin_ctz((u32)found));
                    break;
                }
            }
            one[end] = 1;
        }
    return sum;
}

/* elements put in other places */

static u64 places(u64 length)
{
    fill();
    const __m128i turned = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, -1);
    while (length--)
        for (int k = 0; k < 1024; k += 16) {
            __m128i x = whole_at(one + k), y = whole_at(two + k);
            x = _mm_shuffle_epi8(_mm_shuffle_epi32(x, 0x4E), turned);
            y = _mm_alignr_epi8(y, x, 5);
            x = _mm_unpacklo_epi16(_mm_shufflelo_epi16(x, 0x1B), _mm_srli_si128(y, 3));
            x = _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(x), _mm_castsi128_ps(y), 0x9C));
            whole_at(one + k) = _mm_insert_epi32(x, _mm_extract_epi16(y, 3), 2);
        }
    return mixed_all(one, 1024);
}

/* between packed whole numbers, floats and doubles */

static u64 convert(u64 length)
{
    fill();
    while (length--)
        for (int k = 0; k < 1024; k += 16) {
            __m128 f = _mm_cvtepi32_ps(_mm_srai_epi32(whole_at(one + k), 8));
            __m128d d = _mm_add_pd(_mm_cvtps_pd(f), _mm_cvtepi32_pd(whole_at(two + k)));
            __m128i n = _mm_cvttps_epi32(_mm_mul_ps(f, _mm_set1_ps(3.0f)));
            whole_at(one + k) = _mm_xor_si128(n, _mm_unpacklo_epi64(_mm_cvttpd_epi32(d), _mm_castps_si128(_mm_cvtpd_ps(d))));
        }
    return mixed_all(one, 1024);
}

/* a copy as a C library makes it: 64 bytes a turn, not aligned on one side */

static u64 copy(u64 length)
{
    fill();
    while (length--) {
        for (int round = 0; round < 6; round++)
            for (int k = 0; k < 960; k += 64) {
                __m128i a = loose(one + k + 3), b = loose(one + k + 19), c = loose(one + k + 35), d = loose(one + k + 51);
                whole_at(two + k) = a, whole_at(two + k + 16) = b, whole_at(two + k + 32) = c, whole_at(two + k + 48) = d;
            }
        one[length & 1023] ^= (u8)length;
    }
    return mixed_all(two, 1024);
}

/* SSE4.2's comparison of texts, and crc32 */

static u64 texts(u64 length)
{
    fill();
    u64 sum = 0;
    const __m128i among = _mm_setr_epi8('a', 'z', '0', '9', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    while (length--)
        for (int k = 0; k < 1024; k += 16) {
            __m128i x = loose(one + k);
            sum += (u64)_mm_cmpistri(among, x, _SIDD_CMP_RANGES);
            sum += (u64)_mm_cmpestri(x, 16, loose(two + k), 16, _SIDD_CMP_EQUAL_EACH | _SIDD_NEGATIVE_POLARITY);
            sum = _mm_crc32_u64(sum, *(u64 *)(two + k));
        }
    return sum;
}

static const part parts[] = {
    {"singles", singles}, {"doubles", doubles}, {"masks", masks}, {"roots", roots}, {"whole", whole}, {"limits", limits},
    {"search", search}, {"places", places}, {"convert", convert}, {"copy", copy}, {"texts", texts}, {0, 0},
};
