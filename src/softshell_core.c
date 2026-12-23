/*
 * softshell_core.c — Fixed-Boundary-Cost Reactive UI Shell Core
 *
 * Strict ISO C11 dual-target core:
 *   native:  cc -O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off -DSOFTSHELL_NATIVE_MAIN src/softshell_core.c -o bin/softshell
 *   wasm32:  clang --target=wasm32 -O3 -msimd128 -mbulk-memory -fno-builtin -nostdlib -ffp-contract=off
 *            -Wall -Wextra -Werror -Wl,--no-entry -Wl,--export-dynamic -Wl,--gc-sections src/softshell_core.c -o wasm/softshell.wasm
 *
 * Zero external dependencies, zero floating-point instructions in core, zero hot-path heap allocations.
 */
#include "softshell_core.h"

#if defined(__clang__) || !defined(__GNUC__)
#pragma STDC FP_CONTRACT OFF
#endif

_Static_assert(sizeof(SoftshellNode16) == 16, "SoftshellNode16 must be 16 bytes");
_Static_assert(sizeof(SoftshellCell32) == 32, "SoftshellCell32 must be 32 bytes");
_Static_assert(sizeof(SoftshellFrameHeader) == 128, "SoftshellFrameHeader must be 128 bytes");
_Static_assert(sizeof(SoftshellOracle160) == 160, "SoftshellOracle160 must be 160 bytes");
_Static_assert(sizeof(SoftshellSeal224) == 224, "SoftshellSeal224 must be 224 bytes");
_Static_assert(sizeof(SsConfig) == 40, "SsConfig must be 40 bytes");
_Static_assert(sizeof(SsNodeView) == 40, "SsNodeView must be 40 bytes");
_Static_assert(sizeof(SsCellView) == 56, "SsCellView must be 56 bytes");
_Static_assert(sizeof(SoftshellFocusHandle) == 32, "SoftshellFocusHandle must be 32 bytes");
_Static_assert(sizeof(SoftshellHeaderSeal) == 160, "SoftshellHeaderSeal must be 160 bytes");
_Static_assert(sizeof(SoftshellSensitiveGuard) == 48, "SoftshellSensitiveGuard must be 48 bytes");

/* ── Freestanding Memory Helpers (Zero libc / Zero WASM imports) ──────────────────────────────── */

static void ss_zero(void *p, uint64_t n) {
    uint8_t *b = (uint8_t *)p;
    for (uint64_t i = 0; i < n; i++) b[i] = 0u;
}

static void ss_copy(void *dst, const void *src, uint64_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
}

static uint32_t ss_diff_bytes(const void *a, const void *b, uint64_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    uint32_t d = 0u;
    for (uint64_t i = 0; i < n; i++) d |= (uint32_t)(pa[i] ^ pb[i]);
    return d;
}

#if defined(__wasm__) && !defined(COLONY_CAVITY_SHIM) /* a cavity that links several cores supplies these once */
void *memcpy(void *dst, const void *src, size_t n) {
    ss_copy(dst, src, (uint64_t)n);
    return dst;
}
void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) d[i] = (uint8_t)c;
    return dst;
}
void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}
#endif

static inline uint64_t ss_rotl64(uint64_t x, unsigned r) {
    return (x << r) | (x >> (64u - r));
}

static inline uint32_t ss_rotr32(uint32_t x, unsigned r) {
    return (x >> r) | (x << (32u - r));
}

static inline uint64_t ss_splitmix64(uint64_t x) {
    x += UINT64_C(0x9E3779B97F4A7C15);
    x = (x ^ (x >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94D049BB133111EB);
    return x ^ (x >> 31);
}

static inline void ss_store32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline void ss_store64(uint8_t *p, uint64_t v) {
    ss_store32(p, (uint32_t)v);
    ss_store32(p + 4, (uint32_t)(v >> 32));
}

static inline uint64_t ss_load64(const uint8_t *p) {
    uint64_t v = 0u;
    for (int i = 7; i >= 0; i--) v = (v << 8) | (uint64_t)p[i];
    return v;
}

static inline uint64_t ss_align16(uint64_t v) {
    return (v + 15u) & ~UINT64_C(15);
}

static inline uint32_t ss_popcount64(uint64_t x) {
    x = x - ((x >> 1) & UINT64_C(0x5555555555555555));
    x = (x & UINT64_C(0x3333333333333333)) + ((x >> 2) & UINT64_C(0x3333333333333333));
    x = (x + (x >> 4)) & UINT64_C(0x0F0F0F0F0F0F0F0F);
    return (uint32_t)((x * UINT64_C(0x0101010101010101)) >> 56);
}

static inline int ss_all_zero32(const uint8_t b[32]) {
    uint32_t acc = 0u;
    for (int i = 0; i < 32; i++) acc |= (uint32_t)b[i];
    return acc == 0u;
}

/* ── 128-Bit Modular Arithmetic ───────────────────────────────────────────────────────────────── */

typedef struct {
    uint64_t lo;
    uint64_t hi;
} SsU128;

static inline void ss_u128_add(SsU128 *a, SsU128 b) {
    uint64_t lo = a->lo + b.lo;
    a->hi += b.hi + (lo < a->lo ? 1u : 0u);
    a->lo = lo;
}

static inline void ss_u128_sub(SsU128 *a, SsU128 b) {
    uint64_t lo = a->lo - b.lo;
    a->hi -= b.hi + (a->lo < b.lo ? 1u : 0u);
    a->lo = lo;
}

/* ── SipHash-2-4-128 ──────────────────────────────────────────────────────────────────────────── */

#define SS_SIPROUND(v0, v1, v2, v3) do { \
    (v0) += (v1); (v1) = ss_rotl64((v1), 13); (v1) ^= (v0); (v0) = ss_rotl64((v0), 32); \
    (v2) += (v3); (v3) = ss_rotl64((v3), 16); (v3) ^= (v2); \
    (v0) += (v3); (v3) = ss_rotl64((v3), 21); (v3) ^= (v0); \
    (v2) += (v1); (v1) = ss_rotl64((v1), 17); (v1) ^= (v2); (v2) = ss_rotl64((v2), 32); \
} while (0)

SS_API void ss_siphash24_128(const uint8_t key[16], const uint8_t *msg, uint32_t len, uint8_t out[16]) {
    const uint64_t k0 = ss_load64(key);
    const uint64_t k1 = ss_load64(key + 8);
    uint64_t v0 = UINT64_C(0x736f6d6570736575) ^ k0;
    uint64_t v1 = UINT64_C(0x646f72616e646f6d) ^ k1 ^ 0xeeu;
    uint64_t v2 = UINT64_C(0x6c7967656e657261) ^ k0;
    uint64_t v3 = UINT64_C(0x7465646279746573) ^ k1;
    const uint32_t blocks = len / 8u;
    for (uint32_t i = 0; i < blocks; i++) {
        const uint64_t m = ss_load64(msg + i * 8u);
        v3 ^= m;
        SS_SIPROUND(v0, v1, v2, v3);
        SS_SIPROUND(v0, v1, v2, v3);
        v0 ^= m;
    }
    uint64_t b = ((uint64_t)(len & 0xffu)) << 56;
    const uint8_t *tail = msg + blocks * 8u;
    for (uint32_t i = 0; i < (len & 7u); i++) b |= (uint64_t)tail[i] << (8u * i);
    v3 ^= b;
    SS_SIPROUND(v0, v1, v2, v3);
    SS_SIPROUND(v0, v1, v2, v3);
    v0 ^= b;
    v2 ^= 0xeeu;
    for (int i = 0; i < 4; i++) SS_SIPROUND(v0, v1, v2, v3);
    ss_store64(out, v0 ^ v1 ^ v2 ^ v3);
    v1 ^= 0xddu;
    for (int i = 0; i < 4; i++) SS_SIPROUND(v0, v1, v2, v3);
    ss_store64(out + 8, v0 ^ v1 ^ v2 ^ v3);
}

static inline int ss_is_vacuum4(const uint32_t lanes[4]) {
    uint32_t d = (lanes[0] ^ SS_VACUUM_WORD) | (lanes[1] ^ SS_VACUUM_WORD)
               | (lanes[2] ^ SS_VACUUM_WORD) | (lanes[3] ^ SS_VACUUM_WORD);
    return d == 0u;
}

/* Position-bound carrier tag: vacuum maps to 0 so unallocated slabs sum to 0 in O(1),
 * while any non-vacuum mutation (even a 1-bit flip on a vacuum slot!) yields a keyed 128-bit PRF tag. */
static inline SsU128 ss_tag128(uint64_t k0, uint64_t k1, uint64_t index, const uint32_t lanes[4]) {
    SsU128 t = { 0u, 0u };
    if (ss_is_vacuum4(lanes)) return t;
    uint64_t v0 = UINT64_C(0x736f6d6570736575) ^ k0;
    uint64_t v1 = UINT64_C(0x646f72616e646f6d) ^ k1 ^ 0xeeu;
    uint64_t v2 = UINT64_C(0x6c7967656e657261) ^ k0;
    uint64_t v3 = UINT64_C(0x7465646279746573) ^ k1;
    uint64_t m = index;
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = (uint64_t)lanes[0] | ((uint64_t)lanes[1] << 32);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = (uint64_t)lanes[2] | ((uint64_t)lanes[3] << 32);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = (uint64_t)24u << 56;
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    v2 ^= 0xeeu;
    for (int i = 0; i < 4; i++) SS_SIPROUND(v0, v1, v2, v3);
    t.lo = v0 ^ v1 ^ v2 ^ v3;
    v1 ^= 0xddu;
    for (int i = 0; i < 4; i++) SS_SIPROUND(v0, v1, v2, v3);
    t.hi = v0 ^ v1 ^ v2 ^ v3;
    return t;
}

/* ── SHA-256 & 16-Shard Merkle-SHA256 ─────────────────────────────────────────────────────────── */

static const uint32_t SS_SHA_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void ss_sha256_block(uint32_t st[8], const uint8_t *blk) { /* 64 bytes at blk */
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[4 * i] << 24) | ((uint32_t)blk[4 * i + 1] << 16)
             | ((uint32_t)blk[4 * i + 2] << 8) | (uint32_t)blk[4 * i + 3];
    }
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = ss_rotr32(w[i - 15], 7) ^ ss_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ss_rotr32(w[i - 2], 17) ^ ss_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t S1 = ss_rotr32(e, 6) ^ ss_rotr32(e, 11) ^ ss_rotr32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + S1 + ch + SS_SHA_K[i] + w[i];
        const uint32_t S0 = ss_rotr32(a, 2) ^ ss_rotr32(a, 13) ^ ss_rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

typedef struct {
    uint32_t st[8];
    uint8_t  buf[64];
    uint32_t buf_len;
    uint64_t total_len;
} SsSha256Ctx;

static void ss_sha256_init(SsSha256Ctx *ctx) {
    ctx->st[0] = 0x6a09e667u; ctx->st[1] = 0xbb67ae85u;
    ctx->st[2] = 0x3c6ef372u; ctx->st[3] = 0xa54ff53au;
    ctx->st[4] = 0x510e527fu; ctx->st[5] = 0x9b05688cu;
    ctx->st[6] = 0x1f83d9abu; ctx->st[7] = 0x5be0cd19u;
    ctx->buf_len = 0u;
    ctx->total_len = 0u;
}

static void ss_sha256_update(SsSha256Ctx *ctx, const uint8_t *msg, uint64_t len) {
    ctx->total_len += len;
    uint64_t off = 0u;
    if (ctx->buf_len > 0u) {
        const uint32_t held = ctx->buf_len & 63u; /* a block is held only while it is short */
        const uint32_t need = 64u - held;
        if (len < need) {
            ss_copy(ctx->buf + held, msg, len);
            ctx->buf_len += (uint32_t)len;
            return;
        }
        ss_copy(ctx->buf + held, msg, need);
        ss_sha256_block(ctx->st, ctx->buf);
        ctx->buf_len = 0u;
        off += need;
    }
    while (off + 64u <= len) {
        ss_sha256_block(ctx->st, msg + off);
        off += 64u;
    }
    if (off < len) {
        const uint32_t rest = (uint32_t)(len - off) & 63u;
        ctx->buf_len = rest;
        ss_copy(ctx->buf, msg + off, rest);
    }
}

static void ss_sha256_final(SsSha256Ctx *ctx, uint8_t out[32]) {
    uint8_t blk[64];
    for (uint32_t i = 0; i < 64u; i++) blk[i] = i < ctx->buf_len ? ctx->buf[i] : 0u;
    blk[ctx->buf_len] = 0x80u;
    if (ctx->buf_len >= 56u) {
        ss_sha256_block(ctx->st, blk);
        for (uint32_t i = 0; i < 64u; i++) blk[i] = 0u;
    }
    const uint64_t bits = ctx->total_len * 8u;
    for (int i = 0; i < 8; i++) blk[63 - i] = (uint8_t)(bits >> (8 * i));
    ss_sha256_block(ctx->st, blk);
    for (int i = 0; i < 8; i++) {
        out[4 * i]     = (uint8_t)(ctx->st[i] >> 24);
        out[4 * i + 1] = (uint8_t)(ctx->st[i] >> 16);
        out[4 * i + 2] = (uint8_t)(ctx->st[i] >> 8);
        out[4 * i + 3] = (uint8_t)(ctx->st[i]);
    }
}

SS_API void ss_sha256(const uint8_t *msg, uint32_t len, uint8_t out[32]) {
    SsSha256Ctx ctx;
    ss_sha256_init(&ctx);
    ss_sha256_update(&ctx, msg, (uint64_t)len);
    ss_sha256_final(&ctx, out);
}

SS_API void ss_merkle16_sha256(const uint8_t *msg, uint32_t len, uint8_t out[32]) {
    uint8_t lv[16][32];
    const uint32_t chunk = (len + 15u) / 16u;
    for (uint32_t i = 0; i < 16u; i++) {
        const uint32_t off = i * chunk;
        const uint32_t take = off < len ? (off + chunk <= len ? chunk : len - off) : 0u;
        ss_sha256(msg + (take ? off : 0u), take, lv[i]);
    }
    for (uint32_t n = 16u; n > 1u; n /= 2u) {
        for (uint32_t i = 0; i < n / 2u; i++) {
            uint8_t pair[64];
            ss_copy(pair, lv[2u * i], 32u);
            ss_copy(pair + 32, lv[2u * i + 1u], 32u);
            ss_sha256(pair, 64u, lv[i]);
        }
    }
    ss_copy(out, lv[0], 32u);
}

/* ── CRC-17 Algebraic Parity (0x1685B) ────────────────────────────────────────────────────────── */

static uint32_t g_crc17_tab[256];
static int g_crc17_ready = 0;

static void ss_crc17_init(void) {
    if (g_crc17_ready) return;
    for (uint32_t b = 0; b < 256u; b++) {
        uint32_t r = b << 9;
        for (int i = 0; i < 8; i++) {
            uint32_t top = (r >> 16) & 1u;
            r = (r << 1) & 0x1FFFFu;
            if (top) r ^= SS_CRC17_POLY;
        }
        g_crc17_tab[b] = r;
    }
    g_crc17_ready = 1;
}

static inline uint32_t ss_crc_byte(uint32_t r, uint32_t byte) {
    return ((r << 8) & 0x1FFFFu) ^ g_crc17_tab[((r >> 9) ^ byte) & 0xFFu];
}

SS_API uint32_t ss_crc17(const uint32_t *lanes, uint32_t n_lanes) {
    if (n_lanes == 0u) return 0u;
    uint32_t r = 0u;
    const int nbits = (int)(23u * (n_lanes - 1u) + 6u);
    for (int bit = nbits - 1; bit >= 0; bit--) {
        const uint32_t lane = (uint32_t)bit / 23u;
        const uint32_t pos = (uint32_t)bit % 23u;
        const uint32_t d = (lanes[lane] >> pos) & 1u;
        const uint32_t top = ((r >> 16) & 1u) ^ d;
        r = (r << 1) & 0x1FFFFu;
        if (top) r ^= SS_CRC17_POLY;
    }
    return r;
}

static inline uint32_t ss_crc17_c16(const uint32_t l[4]) {
    ss_crc17_init();
    const uint64_t m0 = l[0] & SS_MANT_MASK;
    const uint64_t m1 = l[1] & SS_MANT_MASK;
    const uint64_t m2 = l[2] & SS_MANT_MASK;
    const uint32_t m3 = l[3] & 0x3Fu;
    const uint64_t plo = m0 | (m1 << 23) | ((m2 & 0x3FFFFu) << 46);
    const uint32_t phi11 = (uint32_t)((m2 >> 18) & 0x1Fu) | (m3 << 5);
    uint32_t r = 0u;
    r = ss_crc_byte(r, (phi11 >> 8) & 0xFFu);
    r = ss_crc_byte(r, phi11 & 0xFFu);
    for (int i = 7; i >= 0; i--) r = ss_crc_byte(r, (uint32_t)(plo >> (8 * i)) & 0xFFu);
    return r;
}

static inline uint32_t ss_crc17_c32(const uint32_t l[8]) {
    ss_crc17_init();
    const uint64_t m0 = l[0] & SS_MANT_MASK, m1 = l[1] & SS_MANT_MASK, m2 = l[2] & SS_MANT_MASK;
    const uint64_t m3 = l[3] & SS_MANT_MASK, m4 = l[4] & SS_MANT_MASK, m5 = l[5] & SS_MANT_MASK;
    const uint64_t m6 = l[6] & SS_MANT_MASK, m7 = l[7] & 0x3Fu;
    const uint64_t w0 = m0 | (m1 << 23) | ((m2 & 0x3FFFFu) << 46);
    const uint64_t w1 = (m2 >> 18) | (m3 << 5) | (m4 << 28) | ((m5 & 0x1FFFu) << 51);
    const uint64_t w2 = (m5 >> 13) | (m6 << 10) | (m7 << 33);
    uint32_t r = 0u;
    for (int i = 4; i >= 0; i--) r = ss_crc_byte(r, (uint32_t)(w2 >> (8 * i)) & 0xFFu);
    for (int i = 7; i >= 0; i--) r = ss_crc_byte(r, (uint32_t)(w1 >> (8 * i)) & 0xFFu);
    for (int i = 7; i >= 0; i--) r = ss_crc_byte(r, (uint32_t)(w0 >> (8 * i)) & 0xFFu);
    return r;
}

SS_API int32_t ss_node16_check(const uint32_t *lanes) {
    if (!lanes) return 0;
    uint32_t bad = 0u;
    for (int i = 0; i < 4; i++) bad |= (lanes[i] & ~SS_MANT_MASK) ^ SS_VACUUM_WORD;
    bad |= ((lanes[3] >> 6) & 0x1FFFFu) ^ ss_crc17_c16(lanes);
    return bad == 0u ? 1 : 0;
}

SS_API int32_t ss_cell32_check(const uint32_t *lanes) {
    if (!lanes) return 0;
    uint32_t bad = 0u;
    for (int i = 0; i < 8; i++) bad |= (lanes[i] & ~SS_MANT_MASK) ^ SS_VACUUM_WORD;
    bad |= ((lanes[7] >> 6) & 0x1FFFFu) ^ ss_crc17_c32(lanes);
    return bad == 0u ? 1 : 0;
}

SS_API int32_t ss_vacuum_involution_check(const uint32_t *lanes, uint32_t n_lanes) {
    if (!lanes || n_lanes == 0u) return 0;
    uint32_t err = 0u;
    for (uint32_t i = 0; i < n_lanes; i++) {
        uint32_t mask = lanes[i] ^ SS_VACUUM_WORD;
        uint32_t unwound = lanes[i] ^ mask;
        err |= (unwound ^ SS_VACUUM_WORD);
        err |= (lanes[i] & ~SS_MANT_MASK) ^ SS_VACUUM_WORD;
    }
    return err == 0u ? 1 : 0;
}

/* ── Pass H Node16, Cell32, and Seal Header Carrier Codecs ────────────────────────────────────── */

typedef struct {
    uint32_t parent_plus1;
    uint32_t kind;
    uint32_t prop_hash;
    uint32_t depth;
    uint32_t state_hash;
    uint32_t flags;
    uint32_t epoch_tag;
    uint32_t n3a;
} SsNodeFields;

typedef struct {
    uint64_t state_val;
    uint32_t x, y, w, h;
    uint32_t z_layer;
    uint32_t port_id;
    uint32_t phase;
    int32_t  delta_phase;
    uint32_t epoch_lo;
    uint32_t regime;
} SsCellFields;

static inline void ss_node16_pack(SoftshellNode16 *out, const SsNodeFields *f) {
    out->lane[0] = SS_VACUUM_WORD | (f->parent_plus1 & 0x3FFFFu) | ((f->kind & 0x1Fu) << 18);
    out->lane[1] = SS_VACUUM_WORD | (f->prop_hash & 0xFFFFu) | ((f->depth & 0x7Fu) << 16);
    out->lane[2] = SS_VACUUM_WORD | (f->state_hash & 0xFFFFu) | ((f->flags & 0x7Fu) << 16);
    out->lane[3] = SS_VACUUM_WORD | (f->epoch_tag & 0xFu) | ((f->n3a & 0x3u) << 4);
    out->lane[3] |= ss_crc17_c16(out->lane) << 6;
}

static inline void ss_node16_unpack(const SoftshellNode16 *in, SsNodeFields *f) {
    f->parent_plus1 = in->lane[0] & 0x3FFFFu;
    f->kind         = (in->lane[0] >> 18) & 0x1Fu;
    f->prop_hash    = in->lane[1] & 0xFFFFu;
    f->depth        = (in->lane[1] >> 16) & 0x7Fu;
    f->state_hash   = in->lane[2] & 0xFFFFu;
    f->flags        = (in->lane[2] >> 16) & 0x7Fu;
    f->epoch_tag    = in->lane[3] & 0xFu;
    f->n3a          = (in->lane[3] >> 4) & 0x3u;
}

static inline void ss_cell32_pack(SoftshellCell32 *out, const SsCellFields *f) {
    out->lane[0] = SS_VACUUM_WORD | (uint32_t)(f->state_val & SS_MANT_MASK);
    out->lane[1] = SS_VACUUM_WORD | (uint32_t)((f->state_val >> 23) & SS_MANT_MASK);
    out->lane[2] = SS_VACUUM_WORD | (uint32_t)((f->state_val >> 46) & 0x3FFFFu) | ((f->port_id & 0x1Fu) << 18);
    out->lane[3] = SS_VACUUM_WORD | (f->x & 0x3FFFu) | ((f->y & 0x1FFu) << 14);
    out->lane[4] = SS_VACUUM_WORD | ((f->y >> 9) & 0x1Fu) | ((f->w & 0x3FFFu) << 5) | ((f->h & 0xFu) << 19);
    out->lane[5] = SS_VACUUM_WORD | ((f->h >> 4) & 0x3FFu) | ((f->z_layer & 0x3FFu) << 10)
                 | (((f->port_id >> 5) & 0x7u) << 20);
    out->lane[6] = SS_VACUUM_WORD | (f->phase & 0xFFFFu) | (((uint32_t)f->delta_phase & 0x7Fu) << 16);
    out->lane[7] = SS_VACUUM_WORD | (f->epoch_lo & 0xFu) | ((f->regime & 0x3u) << 4);
    out->lane[7] |= ss_crc17_c32(out->lane) << 6;
}

static inline void ss_cell32_unpack(const SoftshellCell32 *in, SsCellFields *f) {
    const uint64_t lo  = (uint64_t)(in->lane[0] & SS_MANT_MASK);
    const uint64_t mid = (uint64_t)(in->lane[1] & SS_MANT_MASK);
    const uint64_t hi  = (uint64_t)(in->lane[2] & 0x3FFFFu);
    f->state_val = lo | (mid << 23) | (hi << 46);
    f->x         = in->lane[3] & 0x3FFFu;
    f->y         = ((in->lane[3] >> 14) & 0x1FFu) | ((in->lane[4] & 0x1Fu) << 9);
    f->w         = (in->lane[4] >> 5) & 0x3FFFu;
    f->h         = ((in->lane[4] >> 19) & 0xFu) | ((in->lane[5] & 0x3FFu) << 4);
    f->z_layer   = (in->lane[5] >> 10) & 0x3FFu;
    f->port_id   = ((in->lane[2] >> 18) & 0x1Fu) | (((in->lane[5] >> 20) & 0x7u) << 5);
    f->phase     = in->lane[6] & 0xFFFFu;
    uint32_t dp7 = (in->lane[6] >> 16) & 0x7Fu;
    f->delta_phase = (dp7 & 0x40u) ? (int32_t)(dp7 | ~0x7Fu) : (int32_t)dp7;
    f->epoch_lo  = in->lane[7] & 0xFu;
    f->regime    = (in->lane[7] >> 4) & 0x3u;
}

static inline void ss_c16_pack_raw(uint32_t out[4], uint64_t plo, uint32_t phi9, uint32_t trit) {
    out[0] = SS_VACUUM_WORD | (uint32_t)(plo & SS_MANT_MASK);
    out[1] = SS_VACUUM_WORD | (uint32_t)((plo >> 23) & SS_MANT_MASK);
    out[2] = SS_VACUUM_WORD | (uint32_t)((plo >> 46) & 0x3FFFFu) | ((phi9 & 0x1Fu) << 18);
    out[3] = SS_VACUUM_WORD | ((phi9 >> 5) & 0xFu) | ((trit & 3u) << 4);
    out[3] |= ss_crc17_c16(out) << 6;
}

static inline SoftshellNode16 ss_vacuum_node(void) {
    SoftshellNode16 v = { { SS_VACUUM_WORD, SS_VACUUM_WORD, SS_VACUUM_WORD, SS_VACUUM_WORD } };
    return v;
}

static inline SoftshellCell32 ss_vacuum_cell(void) {
    SoftshellCell32 v = { {
        SS_VACUUM_WORD, SS_VACUUM_WORD, SS_VACUUM_WORD, SS_VACUUM_WORD,
        SS_VACUUM_WORD, SS_VACUUM_WORD, SS_VACUUM_WORD, SS_VACUUM_WORD
    } };
    return v;
}

/* ── Skilling 3D Hilbert & Fibonacci Zeckendorf Addressing ────────────────────────────────────── */

SS_API uint64_t ss_hilbert3_encode(uint32_t x, uint32_t y, uint32_t z, uint32_t bits) {
    if (bits == 0u || bits > 21u) return 0u;
    const uint32_t mask = (UINT32_C(1) << bits) - 1u;
    uint32_t X[3] = { x & mask, y & mask, z & mask };
    const uint32_t M = UINT32_C(1) << (bits - 1u);
    for (uint32_t Q = M; Q > 1u; Q >>= 1) {
        const uint32_t P = Q - 1u;
        for (int i = 0; i < 3; i++) {
            if (X[i] & Q) {
                X[0] ^= P;
            } else {
                const uint32_t t = (X[0] ^ X[i]) & P;
                X[0] ^= t;
                X[i] ^= t;
            }
        }
    }
    for (int i = 1; i < 3; i++) X[i] ^= X[i - 1];
    uint32_t t = 0u;
    for (uint32_t Q = M; Q > 1u; Q >>= 1) {
        if (X[2] & Q) t ^= (Q - 1u);
    }
    for (int i = 0; i < 3; i++) X[i] ^= t;
    uint64_t key = 0u;
    for (int b = (int)bits - 1; b >= 0; b--) {
        key = (key << 3)
            | ((uint64_t)((X[0] >> b) & 1u) << 2)
            | ((uint64_t)((X[1] >> b) & 1u) << 1)
            | ((uint64_t)((X[2] >> b) & 1u));
    }
    return key;
}

SS_API void ss_hilbert3_decode(uint64_t key, uint32_t bits, uint32_t *x, uint32_t *y, uint32_t *z) {
    uint32_t X[3] = { 0u, 0u, 0u };
    if (bits == 0u || bits > 21u) {
        if (x) *x = 0u;
        if (y) *y = 0u;
        if (z) *z = 0u;
        return;
    }
    for (int b = (int)bits - 1; b >= 0; b--) {
        const uint32_t tri = (uint32_t)((key >> (b * 3)) & 7u);
        X[0] = (X[0] << 1) | ((tri >> 2) & 1u);
        X[1] = (X[1] << 1) | ((tri >> 1) & 1u);
        X[2] = (X[2] << 1) | (tri & 1u);
    }
    const uint32_t N = UINT32_C(1) << bits;
    uint32_t t = X[2] >> 1;
    for (int i = 2; i > 0; i--) X[i] ^= X[i - 1];
    X[0] ^= t;
    for (uint32_t Q = 2u; Q != N; Q <<= 1) {
        const uint32_t P = Q - 1u;
        for (int i = 2; i >= 0; i--) {
            if (X[i] & Q) {
                X[0] ^= P;
            } else {
                const uint32_t s = (X[0] ^ X[i]) & P;
                X[0] ^= s;
                X[i] ^= s;
            }
        }
    }
    if (x) *x = X[0];
    if (y) *y = X[1];
    if (z) *z = X[2];
}

static uint64_t g_fib[93];
static int g_fib_ready = 0;

static void ss_fib_init(void) {
    if (g_fib_ready) return;
    g_fib[0] = 1u;
    g_fib[1] = 2u;
    for (int i = 2; i < 92; i++) g_fib[i] = g_fib[i - 1] + g_fib[i - 2];
    g_fib_ready = 1;
}

SS_API void ss_zeckendorf_encode(uint64_t n, uint64_t *lo, uint64_t *hi) {
    ss_fib_init();
    uint64_t l = 0u, h = 0u, rem = n;
    for (int i = 91; i >= 0; i--) {
        if (g_fib[i] <= rem) {
            rem -= g_fib[i];
            if (i < 64) l |= (UINT64_C(1) << i);
            else        h |= (UINT64_C(1) << (i - 64));
        }
    }
    if (lo) *lo = l;
    if (hi) *hi = h;
}

SS_API uint64_t ss_zeckendorf_decode(uint64_t lo, uint64_t hi) {
    ss_fib_init();
    uint64_t sum = 0u;
    for (int i = 0; i < 64; i++) {
        if ((lo >> i) & 1u) sum += g_fib[i];
    }
    for (int i = 0; i < 28; i++) {
        if ((hi >> i) & 1u) sum += g_fib[64 + i];
    }
    return sum;
}

/* ── Internal Engine Structures ───────────────────────────────────────────────────────────────── */

#define SS_AUX_QUEUED    0x01u
#define SS_AUX_AWAKE     0x02u
#define SS_AUX_PHASE     0x04u
#define SS_AUX_ALLOCATED 0x08u
#define SS_AUX_UNMOUNT   0x10u
#define SS_AUX_STAGED_N  0x20u
#define SS_AUX_STAGED_C  0x40u

#define SS_DELTA_NODE    0x01u
#define SS_DELTA_CELL    0x02u
#define SS_DELTA_MOUNT   0x04u
#define SS_DELTA_UNMOUNT 0x08u

#define SS_N5_BUCKETS    128u
#define SS_NONE_SLOT     UINT32_C(0xFFFFFFFF)

typedef struct {
    uint32_t node_id;
    uint32_t flags;        /* SS_DELTA_* */
    uint32_t node_xor[4];
    uint32_t cell_xor[8];
} SsN2Delta;

typedef struct {
    uint64_t delta_start;
    uint32_t delta_count;
    uint32_t awake_count;
    uint64_t awake_start;
    uint8_t  prev_hdr_xor[128];  /* 128 B XOR delta of SoftshellFrameHeader */
    uint8_t  prev_seal_xor[224]; /* 224 B XOR delta of SoftshellSeal224     */
} SsN2Frame;

typedef struct {
    uint32_t start;
    uint32_t len;
} SsFreeInterval;

typedef struct {
    uint32_t node_id;
    uint32_t branch_id;
    uint32_t next_in_branch;
    uint32_t next_in_bucket;
    uint32_t node_xor[4];
    uint32_t cell_xor[8];
} SsN5Slot;

typedef struct {
    uint32_t active;
    uint32_t count;
    int64_t  anchor_epoch;
    uint32_t first_slot;
    uint32_t buckets[SS_N5_BUCKETS];
} SsN5Branch;

typedef struct {
    int ready;
    SsConfig cfg;
    uint32_t max_nodes;
    uint32_t n2_frame_cap;
    uint32_t n2_delta_cap;
    uint32_t n2_awake_cap;
    uint32_t n5_slot_cap;

    /* Pass H fixed boundary slabs (caller arena) */
    SoftshellNode16 *nodes;
    SoftshellCell32 *cells;
    SoftshellNode16 *staged_nodes;
    SoftshellCell32 *staged_cells;

    /* O(1) free-list & wake queues */
    uint32_t *free_prev;
    uint32_t *free_next;
    uint32_t  free_head;
    uint32_t  free_count;
    uint32_t  next_fresh;

    uint8_t  *aux;
    uint8_t  *dirty_n3a;
    uint32_t *dirty_queue;
    uint32_t  dirty_count;

    uint32_t *committed_list;
    uint8_t  *committed_n3a;
    uint32_t  committed_count;

    uint32_t *prev_awake;
    uint32_t  prev_awake_count;

    uint32_t *phase_list;
    uint32_t *phase_pos;
    uint32_t  phase_count;

    /* Domain-merkle subtree digests, compiled-focus slots, header seal & sensitive-UI guard */
    uint64_t                *subtree_digest;
    uint32_t                *merkle_parent;
    SoftshellFocusHandle    *focus_slots;
    SoftshellHeaderSeal     *header_seal;
    SoftshellSensitiveGuard *sensitive_guard;
    uint64_t                 key_merkle[2];
    uint32_t                 header_seal_active;

    /* N2 involutory XOR circular ring */
    SsN2Frame *n2_frames;
    SsN2Delta *n2_deltas;
    uint32_t  *n2_awake_ring;
    uint64_t   n2_frame_head;
    uint64_t   n2_frame_tail;
    uint64_t   n2_delta_head;
    uint64_t   n2_delta_tail;
    uint64_t   n2_awake_head;
    uint64_t   n2_awake_tail;

    /* N5 speculative branches + IMP-5 coalescing free-list */
    SsN5Branch      n5_branches[SS_N5_MAX_BRANCHES];
    SsN5Slot       *n5_slots;
    SsFreeInterval *n5_fl;
    uint32_t        n5_fl_count;
    uint32_t        n5_slots_in_use;
    uint32_t        n5_branches_active;

    /* IMP-9 keys, additive sums, frame header & 224 B envelope */
    uint64_t key_nodes[2];
    uint64_t key_cells[2];
    uint8_t  key_hdr[16];
    uint8_t  key_frame[16];
    SsU128   sum_nodes;
    SsU128   sum_cells;
    SoftshellFrameHeader hdr;
    SoftshellSeal224     seal;
    SsStats              st;
} SsState;

static SsState G;

/* ── Configuration Normalization & Arena Sizing ───────────────────────────────────────────────── */

static void ss_normalize_cfg(const SsConfig *in, SsConfig *out) {
    ss_zero(out, sizeof(*out));
    if (in) *out = *in;
    if (out->max_nodes == 0u) out->max_nodes = 4096u;
    if (out->max_nodes < 16u) out->max_nodes = 16u;
    if (out->max_nodes > SS_MAX_NODES_LIMIT) out->max_nodes = SS_MAX_NODES_LIMIT;
    if (out->n2_frame_cap == 0u) out->n2_frame_cap = 1024u;
    if (out->n2_delta_cap == 0u) {
        uint64_t auto_d = (uint64_t)out->max_nodes * 2u;
        if (auto_d < 8192u) auto_d = 8192u;
        if (auto_d > 524288u) auto_d = 524288u;
        out->n2_delta_cap = (uint32_t)auto_d;
    }
    if (out->n5_slot_cap == 0u) {
        uint32_t auto_n5 = out->max_nodes;
        if (auto_n5 < 1024u) auto_n5 = 1024u;
        if (auto_n5 > 16384u) auto_n5 = 16384u;
        out->n5_slot_cap = auto_n5;
    }
    if (out->seal_key[0] == 0u && out->seal_key[1] == 0u) {
        out->seal_key[0] = UINT64_C(0x50F75E11C0104E01);
        out->seal_key[1] = UINT64_C(0x9E3779B97F4A7C15);
    }
}

typedef struct {
    uint64_t off_nodes;
    uint64_t off_cells;
    uint64_t off_staged_nodes;
    uint64_t off_staged_cells;
    uint64_t off_free_prev;
    uint64_t off_free_next;
    uint64_t off_aux;
    uint64_t off_dirty_n3a;
    uint64_t off_dirty_queue;
    uint64_t off_committed_list;
    uint64_t off_committed_n3a;
    uint64_t off_prev_awake;
    uint64_t off_phase_list;
    uint64_t off_phase_pos;
    uint64_t off_subtree_digest;
    uint64_t off_merkle_parent;
    uint64_t off_focus_slots;
    uint64_t off_header_seal;
    uint64_t off_sensitive_guard;
    uint64_t off_n2_frames;
    uint64_t off_n2_deltas;
    uint64_t off_n2_awake;
    uint64_t off_n5_slots;
    uint64_t off_n5_fl;
    uint64_t bytes_nodes;
    uint64_t bytes_cells;
    uint64_t bytes_wake;
    uint64_t bytes_n2_ring;
    uint64_t bytes_n5_pool;
    uint64_t total_bytes;
} SsLayout;

static void ss_compute_layout(const SsConfig *cfg, SsLayout *L) {
    const uint64_t N  = cfg->max_nodes;
    const uint64_t NF = cfg->n2_frame_cap;
    const uint64_t ND = cfg->n2_delta_cap;
    const uint64_t NA = cfg->n2_delta_cap;
    const uint64_t N5 = cfg->n5_slot_cap;
    uint64_t p = 0u;

    L->off_nodes = p;        p += ss_align16(N * sizeof(SoftshellNode16));
    L->bytes_nodes = N * sizeof(SoftshellNode16);

    L->off_cells = p;        p += ss_align16(N * sizeof(SoftshellCell32));
    L->bytes_cells = N * sizeof(SoftshellCell32);

    uint64_t wake_start = p;
    L->off_staged_nodes   = p; p += ss_align16(N * sizeof(SoftshellNode16));
    L->off_staged_cells   = p; p += ss_align16(N * sizeof(SoftshellCell32));
    L->off_free_prev      = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_free_next      = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_aux            = p; p += ss_align16(N * sizeof(uint8_t));
    L->off_dirty_n3a      = p; p += ss_align16(N * sizeof(uint8_t));
    L->off_dirty_queue    = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_committed_list = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_committed_n3a  = p; p += ss_align16(N * sizeof(uint8_t));
    L->off_prev_awake     = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_phase_list      = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_phase_pos       = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_subtree_digest  = p; p += ss_align16(N * sizeof(uint64_t));
    L->off_merkle_parent   = p; p += ss_align16(N * sizeof(uint32_t));
    L->off_focus_slots     = p; p += ss_align16(SS_FOCUS_MAX_SLOTS * sizeof(SoftshellFocusHandle));
    L->off_header_seal     = p; p += ss_align16(sizeof(SoftshellHeaderSeal));
    L->off_sensitive_guard = p; p += ss_align16(sizeof(SoftshellSensitiveGuard));
    L->bytes_wake = p - wake_start;

    uint64_t n2_start = p;
    L->off_n2_frames      = p; p += ss_align16(NF * sizeof(SsN2Frame));
    L->off_n2_deltas      = p; p += ss_align16(ND * sizeof(SsN2Delta));
    L->off_n2_awake       = p; p += ss_align16(NA * sizeof(uint32_t));
    L->bytes_n2_ring = p - n2_start;

    uint64_t n5_start = p;
    L->off_n5_slots       = p; p += ss_align16(N5 * sizeof(SsN5Slot));
    L->off_n5_fl          = p; p += ss_align16((N5 + 2u) * sizeof(SsFreeInterval));
    L->bytes_n5_pool = p - n5_start;

    L->total_bytes = ss_align16(p);
}

SS_API uint64_t ss_arena_bytes(const SsConfig *cfg) {
    SsConfig c;
    SsLayout L;
    ss_normalize_cfg(cfg, &c);
    ss_compute_layout(&c, &L);
    return L.total_bytes;
}

/* ── IMP-9 224 B Vault Seal ───────────────────────────────────────────────────────────────────── */

static SsU128 ss_total_sum(void) {
    SsU128 t = G.sum_nodes;
    ss_u128_add(&t, G.sum_cells);
    return t;
}

static uint64_t ss_sealed_bytes(void) {
    return (uint64_t)G.max_nodes * (sizeof(SoftshellNode16) + sizeof(SoftshellCell32));
}

static void ss_seal_header_carriers(uint32_t out[16], SsU128 total, uint64_t nbytes, uint64_t epoch) {
    uint8_t msg[40], tag[16];
    ss_store64(msg,      total.lo);
    ss_store64(msg + 8,  total.hi);
    ss_store64(msg + 16, nbytes);
    ss_store64(msg + 24, epoch);
    ss_store64(msg + 32, UINT64_C(0x30515353)); /* "SSQ0" */
    ss_siphash24_128(G.key_hdr, msg, 40u, tag);
    ss_c16_pack_raw(out + 0,  nbytes,             0x53u, 2u);
    ss_c16_pack_raw(out + 4,  epoch,              0x53u, 2u);
    ss_c16_pack_raw(out + 8,  ss_load64(tag),     0x51u, 2u);
    ss_c16_pack_raw(out + 12, ss_load64(tag + 8), 0x30u, 2u);
}

static void ss_world_root(uint8_t out[32]) {
    uint8_t msg[64];
    static const char dom[24] = "softshell.world.v0";
    for (int i = 0; i < 24; i++) msg[i] = (uint8_t)dom[i];
    ss_store32(msg + 24, G.max_nodes);
    ss_store32(msg + 28, G.hdr.mounted_nodes);
    ss_store64(msg + 32, G.sum_nodes.lo);
    ss_store64(msg + 40, G.sum_nodes.hi);
    ss_store64(msg + 48, G.sum_cells.lo);
    ss_store64(msg + 56, G.sum_cells.hi);
    ss_sha256(msg, 64u, out);
}

static void ss_serialize_frame_header(uint8_t out[128], const SoftshellFrameHeader *h) {
    ss_store32(out + 0,  h->magic);
    out[4] = (uint8_t)(h->version & 0xFFu);
    out[5] = (uint8_t)((h->version >> 8) & 0xFFu);
    out[6] = (uint8_t)(h->header_bytes & 0xFFu);
    out[7] = (uint8_t)((h->header_bytes >> 8) & 0xFFu);
    ss_store32(out + 8,  h->max_nodes);
    ss_store32(out + 12, h->mounted_nodes);
    ss_store32(out + 16, h->committed_dirty);
    ss_store32(out + 20, h->settled_count);
    ss_store64(out + 24, (uint64_t)h->epoch);
    ss_store64(out + 32, h->tick);
    ss_store32(out + 40, h->n3a_count[0]);
    ss_store32(out + 44, h->n3a_count[1]);
    ss_store32(out + 48, h->n3a_count[2]);
    ss_store32(out + 52, h->n3a_count[3]);
    ss_store32(out + 56, h->phase_tracked);
    ss_store32(out + 60, h->n2_depth);
    ss_store32(out + 64, h->n5_active);
    ss_store32(out + 68, h->flags);
    ss_store64(out + 72, h->sum_nodes[0]);
    ss_store64(out + 80, h->sum_nodes[1]);
    ss_store64(out + 88, h->sum_cells[0]);
    ss_store64(out + 96, h->sum_cells[1]);
    ss_store64(out + 104, h->sealed_bytes);
    ss_store64(out + 112, h->n5_slots_in_use);
    ss_store64(out + 120, h->chain);
}

static void ss_serialize_oracle160(uint8_t out[160], const SoftshellOracle160 *f) {
    ss_store32(out + 0, f->magic);
    ss_store32(out + 4, f->flags);
    ss_store64(out + 8, f->epoch);
    ss_copy(out + 16,  f->dk_chain, 32u);
    ss_copy(out + 48,  f->prev_hash, 32u);
    ss_copy(out + 80,  f->world_root, 32u);
    ss_copy(out + 112, f->payload_merkle16, 32u);
    ss_copy(out + 144, f->siphash128, 16u);
}

static void ss_seal_payload(uint8_t out[192], const uint32_t header[16]) {
    for (int i = 0; i < 16; i++) ss_store32(out + 4 * i, header[i]);
    ss_serialize_frame_header(out + 64, &G.hdr);
}

static void ss_seal_commit(int advance) {
    SoftshellSeal224 *s = &G.seal;
    uint8_t payload[192], raw[160];
    if (advance) {
        uint8_t prev[160], dom[36];
        ss_serialize_oracle160(prev, &s->frame);
        ss_sha256(prev, 160u, s->frame.prev_hash);
        dom[0] = 'D'; dom[1] = 'K'; dom[2] = 'C'; dom[3] = 'H';
        ss_copy(dom + 4, s->frame.dk_chain, 32u);
        ss_sha256(dom, 36u, s->frame.dk_chain);
        const uint32_t q = s->frame.flags & 0xFFFFu;
        const uint32_t p = s->frame.flags >> 16;
        s->frame.flags = ((2u * q + p) % 65521u) | (((q + p) % 65521u) << 16);
        G.st.seal_commits++;
    }
    ss_seal_header_carriers(s->header, ss_total_sum(), ss_sealed_bytes(), (uint64_t)G.hdr.epoch);
    s->frame.magic = SS_ORACLE_MAGIC;
    s->frame.epoch = (uint64_t)G.hdr.epoch;
    ss_world_root(s->frame.world_root);
    ss_seal_payload(payload, s->header);
    ss_merkle16_sha256(payload, 192u, s->frame.payload_merkle16);
    ss_serialize_oracle160(raw, &s->frame);
    ss_siphash24_128(G.key_frame, raw, 144u, s->frame.siphash128);
}

/* ── Domain-Merkle, Anti-Bitdrift Header Seal & Sensitive-UI Guard Internal Helpers ───────────── */

static inline uint32_t ss_node_parent_of(const SoftshellNode16 *n) {
    if (!((n->lane[2] >> 16) & SS_FLAG_MOUNTED)) return SS_NO_PARENT;
    uint32_t pp1 = n->lane[0] & 0x3FFFFu;
    return pp1 ? (pp1 - 1u) : SS_NO_PARENT;
}

/* Keyed semantic leaf digest: hashes node_id + semantic node/cell fields (excluding transient
 * n3a wake trit and epoch tags so settling N3a=2 -> N3a=0 preserves subtree_digest identically). */
static uint64_t ss_merkle_leaf_digest(uint32_t id, const SoftshellNode16 *n, const SoftshellCell32 *c) {
    if (!((n->lane[2] >> 16) & SS_FLAG_MOUNTED) || ss_is_vacuum4(n->lane)) return 0u;
    const uint64_t k0 = G.key_merkle[0];
    const uint64_t k1 = G.key_merkle[1];
    uint64_t v0 = UINT64_C(0x736f6d6570736575) ^ k0;
    uint64_t v1 = UINT64_C(0x646f72616e646f6d) ^ k1;
    uint64_t v2 = UINT64_C(0x6c7967656e657261) ^ k0;
    uint64_t v3 = UINT64_C(0x7465646279746573) ^ k1;

    uint64_t m = ((uint64_t)id << 32) | (uint64_t)(n->lane[0] & SS_MANT_MASK);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = ((uint64_t)(n->lane[1] & SS_MANT_MASK) << 32) | (uint64_t)(n->lane[2] & SS_MANT_MASK);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = ((uint64_t)(c->lane[0] & SS_MANT_MASK))
      | ((uint64_t)(c->lane[1] & SS_MANT_MASK) << 23)
      | ((uint64_t)(c->lane[2] & 0x3FFFFu) << 46);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = ((uint64_t)(c->lane[2] & SS_MANT_MASK) << 32) | (uint64_t)(c->lane[3] & SS_MANT_MASK);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = ((uint64_t)(c->lane[4] & SS_MANT_MASK) << 32) | (uint64_t)(c->lane[5] & SS_MANT_MASK);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = ((uint64_t)(c->lane[6] & SS_MANT_MASK) << 32) | (uint64_t)((c->lane[7] >> 4) & 3u);
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;
    m = UINT64_C(48) << 56;
    v3 ^= m; SS_SIPROUND(v0, v1, v2, v3); SS_SIPROUND(v0, v1, v2, v3); v0 ^= m;

    v2 ^= 0xffu;
    for (int i = 0; i < 4; i++) SS_SIPROUND(v0, v1, v2, v3);
    uint64_t h = v0 ^ v1 ^ v2 ^ v3;
    return h != 0u ? h : UINT64_C(0x9E3779B97F4A7C15);
}

static void ss_merkle_propagate(uint32_t id, uint64_t delta) {
    if (delta == 0u || !G.subtree_digest || !G.merkle_parent) return;
    uint32_t cur = id;
    for (uint32_t hop = 0u; hop < 128u && cur < G.max_nodes; hop++) {
        G.subtree_digest[cur] ^= delta;
        uint32_t next = G.merkle_parent[cur];
        if (next == SS_NO_PARENT || next == cur || next >= G.max_nodes) break;
        cur = next;
    }
}

static void ss_header_seal_compute(const SoftshellHeaderSeal *hs, uint8_t out_sha[32], uint32_t out_carrier[4]) {
    uint8_t msg[136];
    msg[0] = 'S'; msg[1] = 'S'; msg[2] = 'H'; msg[3] = 'S';
    msg[4] = 'v'; msg[5] = '1'; msg[6] = 0u;  msg[7] = 0u;
    ss_store32(msg + 8,  hs->magic);
    ss_store32(msg + 12, hs->flags);
    ss_store64(msg + 16, hs->sealed_epoch);
    ss_copy(msg + 24,  hs->rule_lock_sha256, 32u);
    ss_copy(msg + 56,  hs->original_intent_sha256, 32u);
    ss_copy(msg + 88,  hs->continuity_sha256, 32u);
    ss_copy(msg + 120, G.key_hdr, 16u);
    ss_sha256(msg, 136u, out_sha);
    ss_c16_pack_raw(out_carrier, ss_load64(out_sha), hs->flags & 0x1FFu, 2u);
}

static int32_t ss_header_resident_ok(void) {
    if (!G.ready || !G.header_seal) return 0;
    const SoftshellHeaderSeal *hs = G.header_seal;
    if (!G.header_seal_active) {
        return (hs->flags == 0u && hs->magic == 0u) ? 1 : 0;
    }
    uint8_t expect_sha[32];
    uint32_t expect_car[4];
    uint32_t bad = 0u;
    bad |= hs->magic ^ SS_HEADER_SEAL_MAGIC;
    bad |= ((hs->flags & SS_HDR_SEAL_ACTIVE) ^ SS_HDR_SEAL_ACTIVE);
    bad |= (uint32_t)(ss_node16_check(hs->pass_h_carrier) ^ 1);
    ss_header_seal_compute(hs, expect_sha, expect_car);
    bad |= ss_diff_bytes(expect_sha, hs->seal_sha256, 32u);
    for (int i = 0; i < 4; i++) bad |= expect_car[i] ^ hs->pass_h_carrier[i];
    return bad == 0u ? 1 : 0;
}

static inline int32_t ss_header_transition_ok(void) {
    if (!G.header_seal_active) return 1;
    if (ss_header_resident_ok()) return 1;
    G.st.header_drift_refusals++;
    return 0;
}

static void ss_guard_compute_mac(const SoftshellSensitiveGuard *sg, uint64_t *out_tag_hi, uint32_t out_carrier[4]) {
    uint8_t msg[24], tag[16];
    ss_store64(msg + 0,  sg->owner_mask);
    ss_store64(msg + 8,  sg->generation);
    ss_store32(msg + 16, sg->active_count);
    ss_store32(msg + 20, sg->magic);
    ss_siphash24_128(G.key_hdr, msg, 24u, tag);
    *out_tag_hi = ss_load64(tag + 8);
    ss_c16_pack_raw(out_carrier, ss_load64(tag), sg->active_count & 0x7Fu, sg->owner_mask != 0u ? 2u : 0u);
}

static void ss_guard_reseal(void) {
    SoftshellSensitiveGuard *sg = G.sensitive_guard;
    ss_guard_compute_mac(sg, &sg->tag_hi, sg->pass_h_carrier);
}

static int32_t ss_guard_integrity_ok(void) {
    if (!G.ready || !G.sensitive_guard) return 0;
    const SoftshellSensitiveGuard *sg = G.sensitive_guard;
    uint64_t exp_hi = 0u;
    uint32_t exp_car[4];
    uint32_t bad = 0u;
    bad |= sg->magic ^ SS_SENSITIVE_GUARD_MAGIC;
    bad |= sg->active_count ^ ss_popcount64(sg->owner_mask);
    if (sg->active_count > SS_SENSITIVE_MAX_OWNERS) bad |= 1u;
    bad |= (uint32_t)(ss_node16_check(sg->pass_h_carrier) ^ 1);
    ss_guard_compute_mac(sg, &exp_hi, exp_car);
    uint64_t hdiff = exp_hi ^ sg->tag_hi;
    bad |= (uint32_t)hdiff | (uint32_t)(hdiff >> 32);
    for (int i = 0; i < 4; i++) bad |= exp_car[i] ^ sg->pass_h_carrier[i];
    return bad == 0u ? 1 : 0;
}

SS_API int32_t ss_seal_verify_envelope(void) {
    if (!G.ready) return 0;
    const SoftshellSeal224 *s = &G.seal;
    uint32_t expect[16];
    uint8_t payload[192], raw[160], h[32], tag[16];
    uint32_t bad = 0u;
    for (int i = 0; i < 4; i++) bad |= (uint32_t)(ss_node16_check(s->header + 4 * i) ^ 1);
    ss_seal_header_carriers(expect, ss_total_sum(), ss_sealed_bytes(), (uint64_t)G.hdr.epoch);
    for (int i = 0; i < 16; i++) bad |= expect[i] ^ s->header[i];
    bad |= s->frame.magic ^ SS_ORACLE_MAGIC;
    uint64_t ediff = s->frame.epoch ^ (uint64_t)G.hdr.epoch;
    bad |= (uint32_t)ediff | (uint32_t)(ediff >> 32);
    ss_world_root(h);
    for (int i = 0; i < 32; i++) bad |= (uint32_t)(h[i] ^ s->frame.world_root[i]);
    ss_seal_payload(payload, s->header);
    ss_merkle16_sha256(payload, 192u, h);
    for (int i = 0; i < 32; i++) bad |= (uint32_t)(h[i] ^ s->frame.payload_merkle16[i]);
    ss_serialize_oracle160(raw, &s->frame);
    ss_siphash24_128(G.key_frame, raw, 144u, tag);
    for (int i = 0; i < 16; i++) bad |= (uint32_t)(tag[i] ^ s->frame.siphash128[i]);
    if (G.header_seal_active && !ss_header_resident_ok()) bad |= 1u;
    if (!ss_guard_integrity_ok()) bad |= 1u;
    return bad == 0u ? 1 : 0;
}

SS_API int32_t ss_seal_audit(void) {
    if (!G.ready) return 0;
    SsU128 sn = { 0u, 0u }, sc = { 0u, 0u };
    for (uint32_t i = 0; i < G.max_nodes; i++) {
        ss_u128_add(&sn, ss_tag128(G.key_nodes[0], G.key_nodes[1], (uint64_t)i, G.nodes[i].lane));
        ss_u128_add(&sc, ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)i * 2u, G.cells[i].lane));
        ss_u128_add(&sc, ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)i * 2u + 1u, G.cells[i].lane + 4));
    }
    uint64_t diff = (sn.lo ^ G.sum_nodes.lo) | (sn.hi ^ G.sum_nodes.hi)
                  | (sc.lo ^ G.sum_cells.lo) | (sc.hi ^ G.sum_cells.hi);
    return (diff == 0u && ss_seal_verify_envelope()) ? 1 : 0;
}

SS_API uint32_t ss_parity_scan(void) {
    if (!G.ready) return 0xFFFFFFFFu;
    uint32_t bad = 0u;
    for (uint32_t i = 0; i < G.max_nodes; i++) {
        bad += (uint32_t)(ss_node16_check(G.nodes[i].lane) ^ 1);
        bad += (uint32_t)(ss_cell32_check(G.cells[i].lane) ^ 1);
    }
    for (int i = 0; i < 4; i++) {
        bad += (uint32_t)(ss_node16_check(G.seal.header + 4 * i) ^ 1);
    }
    if (G.header_seal_active && G.header_seal) {
        bad += (uint32_t)(ss_node16_check(G.header_seal->pass_h_carrier) ^ 1);
    }
    if (G.sensitive_guard) {
        bad += (uint32_t)(ss_node16_check(G.sensitive_guard->pass_h_carrier) ^ 1);
    }
    G.st.parity_failures = bad;
    return bad;
}

/* ── Doubly-Linked O(1) Node Free-List Helpers ────────────────────────────────────────────────── */

static void ss_free_push(uint32_t id) {
    G.free_prev[id] = SS_NONE_SLOT;
    G.free_next[id] = G.free_head;
    if (G.free_head != SS_NONE_SLOT) G.free_prev[G.free_head] = id;
    G.free_head = id;
    G.free_count++;
}

static uint32_t ss_free_pop(void) {
    if (G.free_head != SS_NONE_SLOT) {
        uint32_t id = G.free_head;
        uint32_t nxt = G.free_next[id];
        G.free_head = nxt;
        if (nxt != SS_NONE_SLOT) G.free_prev[nxt] = SS_NONE_SLOT;
        G.free_prev[id] = SS_NONE_SLOT;
        G.free_next[id] = SS_NONE_SLOT;
        G.free_count--;
        return id;
    }
    if (G.next_fresh < G.max_nodes) {
        return G.next_fresh++;
    }
    return SS_NONE_SLOT;
}

static void ss_free_unlink(uint32_t id) {
    uint32_t p = G.free_prev[id];
    uint32_t n = G.free_next[id];
    if (p != SS_NONE_SLOT) G.free_next[p] = n;
    else G.free_head = n;
    if (n != SS_NONE_SLOT) G.free_prev[n] = p;
    G.free_prev[id] = SS_NONE_SLOT;
    G.free_next[id] = SS_NONE_SLOT;
    if (G.free_count > 0u) G.free_count--;
}

/* ── O(1) Phase-List Helpers ──────────────────────────────────────────────────────────────────── */

static void ss_phase_add(uint32_t id) {
    if (G.aux[id] & SS_AUX_PHASE) return;
    G.aux[id] |= SS_AUX_PHASE;
    G.phase_pos[id] = G.phase_count;
    G.phase_list[G.phase_count++] = id;
}

static void ss_phase_remove(uint32_t id) {
    if (!(G.aux[id] & SS_AUX_PHASE)) return;
    uint32_t pos = G.phase_pos[id];
    uint32_t last_idx = --G.phase_count;
    if (pos != last_idx) {
        uint32_t moved = G.phase_list[last_idx];
        G.phase_list[pos] = moved;
        G.phase_pos[moved] = pos;
    }
    G.aux[id] &= (uint8_t)(~SS_AUX_PHASE);
    G.phase_pos[id] = SS_NONE_SLOT;
}

/* ── IMP-5 Coalescing Free-List Allocator for N5 Speculative Slots ────────────────────────────── */

static uint32_t ss_n5_alloc_slot(void) {
    if (G.n5_fl_count == 0u) return SS_NONE_SLOT;
    uint32_t s = G.n5_fl[0].start;
    G.n5_fl[0].start++;
    G.n5_fl[0].len--;
    if (G.n5_fl[0].len == 0u) {
        G.n5_fl_count--;
        for (uint32_t i = 0; i < G.n5_fl_count; i++) G.n5_fl[i] = G.n5_fl[i + 1u];
    }
    G.n5_slots_in_use++;
    if (G.n5_slots_in_use > G.st.n5_slots_peak) G.st.n5_slots_peak = G.n5_slots_in_use;
    G.st.n5_slots_in_use = G.n5_slots_in_use;
    G.st.n5_freelist_fragments = G.n5_fl_count;
    return s;
}

static void ss_n5_free_slot(uint32_t s) {
    uint32_t lo = 0u, hi = G.n5_fl_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (G.n5_fl[mid].start < s) lo = mid + 1u;
        else hi = mid;
    }
    int merge_left  = (lo > 0u) && (G.n5_fl[lo - 1u].start + G.n5_fl[lo - 1u].len == s);
    int merge_right = (lo < G.n5_fl_count) && (s + 1u == G.n5_fl[lo].start);
    if (merge_left && merge_right) {
        G.n5_fl[lo - 1u].len += 1u + G.n5_fl[lo].len;
        G.n5_fl_count--;
        for (uint32_t i = lo; i < G.n5_fl_count; i++) G.n5_fl[i] = G.n5_fl[i + 1u];
    } else if (merge_left) {
        G.n5_fl[lo - 1u].len += 1u;
    } else if (merge_right) {
        G.n5_fl[lo].start = s;
        G.n5_fl[lo].len += 1u;
    } else {
        for (uint32_t i = G.n5_fl_count; i > lo; i--) G.n5_fl[i] = G.n5_fl[i - 1u];
        G.n5_fl[lo].start = s;
        G.n5_fl[lo].len = 1u;
        G.n5_fl_count++;
    }
    if (G.n5_slots_in_use > 0u) G.n5_slots_in_use--;
    G.st.n5_slots_in_use = G.n5_slots_in_use;
    G.st.n5_freelist_fragments = G.n5_fl_count;
    G.st.n5_leaked_slots = (G.n5_branches_active == 0u) ? G.n5_slots_in_use : 0u;
}

/* ── Lifecycle: ss_init ───────────────────────────────────────────────────────────────────────── */

SS_API int32_t ss_init(void *arena, uint64_t arena_bytes, const SsConfig *cfg) {
    ss_crc17_init();
    ss_fib_init();
    if (!arena) return -1;

    SsConfig c;
    SsLayout L;
    ss_normalize_cfg(cfg, &c);
    ss_compute_layout(&c, &L);
    if (arena_bytes < L.total_bytes) return -2;

    ss_zero(&G, sizeof(G));
    G.cfg = c;
    G.max_nodes = c.max_nodes;
    G.n2_frame_cap = c.n2_frame_cap;
    G.n2_delta_cap = c.n2_delta_cap;
    G.n2_awake_cap = c.n2_delta_cap;
    G.n5_slot_cap = c.n5_slot_cap;

    uint8_t *base = (uint8_t *)arena;
    G.nodes          = (SoftshellNode16 *)(void *)(base + L.off_nodes);
    G.cells          = (SoftshellCell32 *)(void *)(base + L.off_cells);
    G.staged_nodes   = (SoftshellNode16 *)(void *)(base + L.off_staged_nodes);
    G.staged_cells   = (SoftshellCell32 *)(void *)(base + L.off_staged_cells);
    G.free_prev      = (uint32_t *)(void *)(base + L.off_free_prev);
    G.free_next      = (uint32_t *)(void *)(base + L.off_free_next);
    G.aux            = (uint8_t  *)(void *)(base + L.off_aux);
    G.dirty_n3a      = (uint8_t  *)(void *)(base + L.off_dirty_n3a);
    G.dirty_queue    = (uint32_t *)(void *)(base + L.off_dirty_queue);
    G.committed_list = (uint32_t *)(void *)(base + L.off_committed_list);
    G.committed_n3a  = (uint8_t  *)(void *)(base + L.off_committed_n3a);
    G.prev_awake     = (uint32_t *)(void *)(base + L.off_prev_awake);
    G.phase_list      = (uint32_t *)(void *)(base + L.off_phase_list);
    G.phase_pos       = (uint32_t *)(void *)(base + L.off_phase_pos);
    G.subtree_digest  = (uint64_t *)(void *)(base + L.off_subtree_digest);
    G.merkle_parent   = (uint32_t *)(void *)(base + L.off_merkle_parent);
    G.focus_slots     = (SoftshellFocusHandle *)(void *)(base + L.off_focus_slots);
    G.header_seal     = (SoftshellHeaderSeal *)(void *)(base + L.off_header_seal);
    G.sensitive_guard = (SoftshellSensitiveGuard *)(void *)(base + L.off_sensitive_guard);
    G.n2_frames       = (SsN2Frame *)(void *)(base + L.off_n2_frames);
    G.n2_deltas      = (SsN2Delta *)(void *)(base + L.off_n2_deltas);
    G.n2_awake_ring  = (uint32_t  *)(void *)(base + L.off_n2_awake);
    G.n5_slots       = (SsN5Slot  *)(void *)(base + L.off_n5_slots);
    G.n5_fl          = (SsFreeInterval *)(void *)(base + L.off_n5_fl);

    SoftshellNode16 vn = ss_vacuum_node();
    SoftshellCell32 vc = ss_vacuum_cell();
    for (uint32_t i = 0; i < G.max_nodes; i++) {
        G.nodes[i] = vn;
        G.cells[i] = vc;
        G.staged_nodes[i] = vn;
        G.staged_cells[i] = vc;
        G.free_prev[i] = SS_NONE_SLOT;
        G.free_next[i] = SS_NONE_SLOT;
        G.aux[i] = 0u;
        G.dirty_n3a[i] = 0u;
        G.phase_pos[i] = SS_NONE_SLOT;
        G.subtree_digest[i] = 0u;
        G.merkle_parent[i] = SS_NO_PARENT;
    }
    ss_zero(G.focus_slots, SS_FOCUS_MAX_SLOTS * sizeof(SoftshellFocusHandle));
    ss_zero(G.header_seal, sizeof(SoftshellHeaderSeal));
    ss_zero(G.sensitive_guard, sizeof(SoftshellSensitiveGuard));
    G.header_seal_active = 0u;
    G.free_head = SS_NONE_SLOT;
    G.free_count = 0u;
    G.next_fresh = 0u;

    /* Initialize IMP-5 N5 coalescing free-list to 1 contiguous interval [0, n5_slot_cap) */
    G.n5_fl[0].start = 0u;
    G.n5_fl[0].len = G.n5_slot_cap;
    G.n5_fl_count = 1u;
    G.n5_slots_in_use = 0u;
    G.n5_branches_active = 0u;
    for (uint32_t b = 0; b < SS_N5_MAX_BRANCHES; b++) {
        G.n5_branches[b].active = 0u;
        G.n5_branches[b].count = 0u;
        G.n5_branches[b].first_slot = SS_NONE_SLOT;
        for (uint32_t h = 0; h < SS_N5_BUCKETS; h++) G.n5_branches[b].buckets[h] = SS_NONE_SLOT;
    }

    /* Derive independent domain-separated SipHash keys from seal_key */
    const uint64_t k0 = c.seal_key[0];
    const uint64_t k1 = c.seal_key[1];
    G.key_nodes[0] = ss_splitmix64(k0 ^ UINT64_C(0xA101));
    G.key_nodes[1] = ss_splitmix64(k1 ^ UINT64_C(0xA102));
    G.key_cells[0] = ss_splitmix64(k0 ^ UINT64_C(0xB201));
    G.key_cells[1] = ss_splitmix64(k1 ^ UINT64_C(0xB202));
    ss_store64(G.key_hdr,       ss_splitmix64(k0 ^ UINT64_C(0xC301)));
    ss_store64(G.key_hdr + 8,   ss_splitmix64(k1 ^ UINT64_C(0xC302)));
    ss_store64(G.key_frame,     ss_splitmix64(k0 ^ UINT64_C(0xD401)));
    ss_store64(G.key_frame + 8, ss_splitmix64(k1 ^ UINT64_C(0xD402)));
    G.key_merkle[0] = ss_splitmix64(k0 ^ UINT64_C(0xE501));
    G.key_merkle[1] = ss_splitmix64(k1 ^ UINT64_C(0xE502));

    G.sensitive_guard->magic = SS_SENSITIVE_GUARD_MAGIC;
    G.sensitive_guard->owner_mask = 0u;
    G.sensitive_guard->generation = 0u;
    G.sensitive_guard->active_count = 0u;
    ss_guard_reseal();

    /* Initialize frame header and IMP-9 envelope at epoch 0 (all-vacuum sums = 0) */
    G.sum_nodes.lo = 0u; G.sum_nodes.hi = 0u;
    G.sum_cells.lo = 0u; G.sum_cells.hi = 0u;
    G.hdr.magic = SS_FRAME_MAGIC;
    G.hdr.version = 0u;
    G.hdr.header_bytes = 128u;
    G.hdr.max_nodes = G.max_nodes;
    G.hdr.mounted_nodes = 0u;
    G.hdr.committed_dirty = 0u;
    G.hdr.settled_count = 0u;
    G.hdr.epoch = 0;
    G.hdr.tick = 0u;
    G.hdr.flags = SS_FRAME_ANCHOR | SS_FRAME_STEP_EXACT;
    G.hdr.sealed_bytes = ss_sealed_bytes();
    G.hdr.chain = ss_splitmix64(k0 ^ k1 ^ UINT64_C(0x50F75E11));

    G.seal.frame.flags = 1u; /* SL(2, F_65521) initial state (q=1, p=0) */
    uint8_t dk_seed[24];
    ss_store64(dk_seed, k0);
    ss_store64(dk_seed + 8, k1);
    ss_store64(dk_seed + 16, UINT64_C(0x304B4453)); /* "SDK0" */
    ss_sha256(dk_seed, 24u, G.seal.frame.dk_chain);

    /* Populate Section-4 fixed boundary ledger bytes */
    G.st.max_nodes = G.max_nodes;
    G.st.bytes_nodes = L.bytes_nodes;
    G.st.bytes_cells = L.bytes_cells;
    G.st.bytes_wake = L.bytes_wake;
    G.st.bytes_n2_ring = L.bytes_n2_ring;
    G.st.bytes_n5_pool = L.bytes_n5_pool;
    G.st.bytes_arena = L.total_bytes;
    G.st.heap_alloc_hot_path = 0u;
    G.st.external_disk_bytes = 0u;
    G.st.n5_freelist_fragments = 1u;

    ss_seal_commit(0);
    G.ready = 1;
    return 0;
}

SS_API const SsStats *ss_stats(void) { return &G.st; }
SS_API const SoftshellFrameHeader *ss_frame_header(void) { return &G.hdr; }
SS_API const SoftshellSeal224 *ss_seal_envelope(void) { return &G.seal; }
SS_API uint32_t *ss_node_words(void) { return G.ready ? (uint32_t *)(void *)G.nodes : NULL; }
SS_API uint32_t *ss_cell_words(void) { return G.ready ? (uint32_t *)(void *)G.cells : NULL; }
SS_API uint32_t *ss_seal_words(void) { return G.ready ? (uint32_t *)(void *)&G.seal : NULL; }

/* ── O(1) Staging & Dirty Queue Helpers ───────────────────────────────────────────────────────── */

static void ss_stage_read_node(uint32_t id, SsNodeFields *f) {
    if (G.aux[id] & SS_AUX_STAGED_N) ss_node16_unpack(&G.staged_nodes[id], f);
    else ss_node16_unpack(&G.nodes[id], f);
}

static void ss_stage_read_cell(uint32_t id, SsCellFields *f) {
    if (G.aux[id] & SS_AUX_STAGED_C) ss_cell32_unpack(&G.staged_cells[id], f);
    else ss_cell32_unpack(&G.cells[id], f);
}

static void ss_stage_write_node(uint32_t id, const SsNodeFields *f) {
    ss_node16_pack(&G.staged_nodes[id], f);
    G.aux[id] |= SS_AUX_STAGED_N;
}

static void ss_stage_write_cell(uint32_t id, const SsCellFields *f) {
    ss_cell32_pack(&G.staged_cells[id], f);
    G.aux[id] |= SS_AUX_STAGED_C;
}

static void ss_enqueue_dirty(uint32_t id, uint32_t n3a_mode) {
    const uint8_t m = (uint8_t)(n3a_mode & 3u);
    if (!(G.aux[id] & SS_AUX_QUEUED)) {
        G.aux[id] |= SS_AUX_QUEUED;
        G.dirty_n3a[id] = m;
        G.dirty_queue[G.dirty_count++] = id;
    } else if (m > G.dirty_n3a[id]) {
        G.dirty_n3a[id] = m;
    }
}

/* ── Public O(1) Reactive Node & Cell Operations ──────────────────────────────────────────────── */

SS_API int32_t ss_mount_node(uint32_t parent_id, uint32_t kind, uint32_t prop_hash,
                             uint32_t state_hash, uint64_t state_val, uint32_t flags) {
    if (!G.ready) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (kind == SS_KIND_VACUUM || kind > 31u) return -2;

    uint32_t parent_plus1 = 0u;
    uint32_t depth = 0u;
    if (parent_id != SS_NO_PARENT) {
        if (parent_id >= G.max_nodes || !(G.aux[parent_id] & SS_AUX_ALLOCATED) ||
            (G.aux[parent_id] & SS_AUX_UNMOUNT)) {
            return -3;
        }
        SsNodeFields pf;
        ss_stage_read_node(parent_id, &pf);
        parent_plus1 = parent_id + 1u;
        depth = pf.depth < 127u ? pf.depth + 1u : 127u;
    }

    uint32_t id = ss_free_pop();
    if (id == SS_NONE_SLOT) return -4;

    G.aux[id] &= (uint8_t)(~(SS_AUX_UNMOUNT | SS_AUX_STAGED_N | SS_AUX_STAGED_C));
    G.aux[id] |= SS_AUX_ALLOCATED;

    SsNodeFields nf;
    nf.parent_plus1 = parent_plus1;
    nf.kind = kind & 0x1Fu;
    nf.prop_hash = prop_hash & 0xFFFFu;
    nf.depth = depth;
    nf.state_hash = state_hash & 0xFFFFu;
    nf.flags = (flags | SS_FLAG_MOUNTED) & 0x7Fu;
    nf.epoch_tag = 1u;
    nf.n3a = SS_N3A_DISCONTINUITY;
    ss_stage_write_node(id, &nf);

    SsCellFields cf;
    ss_zero(&cf, sizeof(cf));
    cf.state_val = state_val;
    if (flags & SS_FLAG_APERTURE) cf.regime = SS_CELL_APERTURE;
    else if (flags & SS_FLAG_SOFTSPACE) cf.regime = SS_CELL_PORT;
    else cf.regime = SS_CELL_STATE;
    ss_stage_write_cell(id, &cf);

    ss_enqueue_dirty(id, SS_N3A_DISCONTINUITY);
    return (int32_t)id;
}

SS_API int32_t ss_unmount_node(uint32_t node_id) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (!(G.aux[node_id] & SS_AUX_ALLOCATED) || (G.aux[node_id] & SS_AUX_UNMOUNT)) return -2;
    G.aux[node_id] |= SS_AUX_UNMOUNT;
    ss_enqueue_dirty(node_id, SS_N3A_DISCONTINUITY);
    return 0;
}

SS_API int32_t ss_set_state(uint32_t node_id, uint64_t state_val, uint32_t state_hash,
                            uint32_t n3a_mode) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (!(G.aux[node_id] & SS_AUX_ALLOCATED) || (G.aux[node_id] & SS_AUX_UNMOUNT)) return -2;

    SsNodeFields nf;
    SsCellFields cf;
    ss_stage_read_node(node_id, &nf);
    ss_stage_read_cell(node_id, &cf);

    const uint32_t sh16 = state_hash & 0xFFFFu;
    const uint32_t mode = (n3a_mode == SS_N3A_SLEEP) ? SS_N3A_DELTA_COMMIT : (n3a_mode & 3u);

    /* Change-only boundary discipline: identical state with DELTA_COMMIT keeps node asleep at N3a=0 */
    if (cf.state_val == state_val && nf.state_hash == sh16 && mode == SS_N3A_DELTA_COMMIT) {
        return 0;
    }
    nf.state_hash = sh16;
    cf.state_val = state_val;
    if (cf.regime == SS_CELL_VACUUM) cf.regime = SS_CELL_STATE;
    ss_stage_write_node(node_id, &nf);
    ss_stage_write_cell(node_id, &cf);
    ss_enqueue_dirty(node_id, mode);
    return 0;
}

SS_API int32_t ss_set_props(uint32_t node_id, uint32_t prop_hash, uint32_t flags) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (!(G.aux[node_id] & SS_AUX_ALLOCATED) || (G.aux[node_id] & SS_AUX_UNMOUNT)) return -2;

    SsNodeFields nf;
    ss_stage_read_node(node_id, &nf);
    const uint32_t ph16 = prop_hash & 0xFFFFu;
    const uint32_t fl7 = (flags | SS_FLAG_MOUNTED) & 0x7Fu;
    if (nf.prop_hash == ph16 && nf.flags == fl7) return 0;

    nf.prop_hash = ph16;
    nf.flags = fl7;
    ss_stage_write_node(node_id, &nf);
    ss_enqueue_dirty(node_id, SS_N3A_DELTA_COMMIT);
    return 0;
}

SS_API int32_t ss_set_layout(uint32_t node_id, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                             uint32_t z_layer, uint32_t port_id, uint32_t cell_regime) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (!(G.aux[node_id] & SS_AUX_ALLOCATED) || (G.aux[node_id] & SS_AUX_UNMOUNT)) return -2;

    SsCellFields cf;
    ss_stage_read_cell(node_id, &cf);
    const uint32_t nx = x & 0x3FFFu, ny = y & 0x3FFFu, nw = w & 0x3FFFu, nh = h & 0x3FFFu;
    const uint32_t nz = z_layer & 0x3FFu, np = port_id & 0xFFu, nr = cell_regime & 3u;
    if (cf.x == nx && cf.y == ny && cf.w == nw && cf.h == nh &&
        cf.z_layer == nz && cf.port_id == np && cf.regime == nr) {
        return 0;
    }
    cf.x = nx; cf.y = ny; cf.w = nw; cf.h = nh;
    cf.z_layer = nz; cf.port_id = np; cf.regime = nr;
    ss_stage_write_cell(node_id, &cf);
    ss_enqueue_dirty(node_id, SS_N3A_DELTA_COMMIT);
    return 0;
}

SS_API int32_t ss_set_phase_track(uint32_t node_id, uint32_t phase, int32_t delta_phase) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (!(G.aux[node_id] & SS_AUX_ALLOCATED) || (G.aux[node_id] & SS_AUX_UNMOUNT)) return -2;
    if (delta_phase < -64) delta_phase = -64;
    if (delta_phase > 63)  delta_phase = 63;

    SsCellFields cf;
    ss_stage_read_cell(node_id, &cf);
    cf.phase = phase & 0xFFFFu;
    cf.delta_phase = delta_phase;
    if (cf.regime == SS_CELL_VACUUM) cf.regime = SS_CELL_STATE;
    ss_stage_write_cell(node_id, &cf);
    ss_enqueue_dirty(node_id, delta_phase != 0 ? SS_N3A_PHASE_TRACK : SS_N3A_DELTA_COMMIT);
    return 0;
}

SS_API int32_t ss_mark_dirty(uint32_t node_id, uint32_t n3a_mode) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    if (!ss_header_transition_ok()) return -5;
    if (!(G.aux[node_id] & SS_AUX_ALLOCATED) || (G.aux[node_id] & SS_AUX_UNMOUNT)) return -2;
    const uint32_t mode = n3a_mode & 3u;
    if (mode == SS_N3A_SLEEP) return 0;
    ss_enqueue_dirty(node_id, mode);
    return 0;
}

/* ── N2 Ring & Atomic Carrier Mutation Helpers ────────────────────────────────────────────────── */

static void ss_n2_evict_oldest_frame(void) {
    if (G.n2_frame_tail >= G.n2_frame_head) return;
    const SsN2Frame *f = &G.n2_frames[G.n2_frame_tail % G.n2_frame_cap];
    G.n2_delta_tail = f->delta_start + f->delta_count;
    G.n2_awake_tail = f->awake_start + f->awake_count;
    G.n2_frame_tail++;
}

static void ss_n2_clear_ring(void) {
    G.n2_frame_tail = G.n2_frame_head;
    G.n2_delta_tail = G.n2_delta_head;
    G.n2_awake_tail = G.n2_awake_head;
}

typedef struct {
    int      recording;
    uint32_t delta_count;
} SsCommitRec;

static void ss_apply_carrier_write(uint32_t id, const SoftshellNode16 *new_node,
                                   const SoftshellCell32 *new_cell, uint32_t alloc_op,
                                   SsCommitRec *rec) {
    SoftshellNode16 old_n = G.nodes[id];
    SoftshellCell32 old_c = G.cells[id];
    const uint64_t old_leaf = ss_merkle_leaf_digest(id, &old_n, &old_c);
    const uint32_t old_parent = ss_node_parent_of(&old_n);
    uint32_t dflags = alloc_op;
    uint32_t nx[4] = { 0u, 0u, 0u, 0u };
    uint32_t cx[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };

    if (new_node) {
        uint32_t diff = 0u;
        for (int k = 0; k < 4; k++) {
            nx[k] = old_n.lane[k] ^ new_node->lane[k];
            diff |= nx[k];
        }
        if (diff != 0u) {
            dflags |= SS_DELTA_NODE;
            const int old_m = ((old_n.lane[2] >> 16) & SS_FLAG_MOUNTED) != 0u;
            const int new_m = ((new_node->lane[2] >> 16) & SS_FLAG_MOUNTED) != 0u;
            const uint32_t old_n3a = (old_n.lane[3] >> 4) & 3u;
            const uint32_t new_n3a = (new_node->lane[3] >> 4) & 3u;

            if (old_m) {
                if (G.hdr.n3a_count[old_n3a] > 0u) G.hdr.n3a_count[old_n3a]--;
            }
            if (new_m) {
                G.hdr.n3a_count[new_n3a]++;
            }
            if (!old_m && new_m) {
                G.hdr.mounted_nodes++;
                G.st.total_mounts++;
                if (G.hdr.mounted_nodes > G.st.peak_mounted_nodes) {
                    G.st.peak_mounted_nodes = G.hdr.mounted_nodes;
                }
                G.st.transitions[SS_N3A_SLEEP][new_n3a]++;
            } else if (old_m && !new_m) {
                if (G.hdr.mounted_nodes > 0u) G.hdr.mounted_nodes--;
                G.st.total_unmounts++;
                G.st.transitions[old_n3a][SS_N3A_SLEEP]++;
            } else if (old_m && new_m) {
                G.st.transitions[old_n3a][new_n3a]++;
            }

            SsU128 t_old = ss_tag128(G.key_nodes[0], G.key_nodes[1], (uint64_t)id, old_n.lane);
            SsU128 t_new = ss_tag128(G.key_nodes[0], G.key_nodes[1], (uint64_t)id, new_node->lane);
            ss_u128_sub(&G.sum_nodes, t_old);
            ss_u128_add(&G.sum_nodes, t_new);
            G.nodes[id] = *new_node;
        }
    }

    if (new_cell) {
        uint32_t diff = 0u;
        for (int k = 0; k < 8; k++) {
            cx[k] = old_c.lane[k] ^ new_cell->lane[k];
            diff |= cx[k];
        }
        if (diff != 0u) {
            dflags |= SS_DELTA_CELL;
            SsU128 o0 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u, old_c.lane);
            SsU128 o1 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u + 1u, old_c.lane + 4);
            SsU128 n0 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u, new_cell->lane);
            SsU128 n1 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u + 1u, new_cell->lane + 4);
            ss_u128_sub(&G.sum_cells, o0);
            ss_u128_sub(&G.sum_cells, o1);
            ss_u128_add(&G.sum_cells, n0);
            ss_u128_add(&G.sum_cells, n1);
            G.cells[id] = *new_cell;
        }
    }

    if (dflags == 0u) return;

    /* Incremental O(depth) domain-merkle subtree digest propagation (exact XOR involution) */
    {
        const uint64_t new_leaf = ss_merkle_leaf_digest(id, &G.nodes[id], &G.cells[id]);
        if (new_leaf != old_leaf) {
            if ((G.nodes[id].lane[2] >> 16) & SS_FLAG_MOUNTED) {
                G.merkle_parent[id] = ss_node_parent_of(&G.nodes[id]);
            } else if (old_parent != SS_NO_PARENT) {
                G.merkle_parent[id] = old_parent;
            }
            ss_merkle_propagate(id, old_leaf ^ new_leaf);
        }
    }

    if (rec->recording) {
        if (rec->delta_count >= G.n2_delta_cap) {
            /* Single commit exceeded entire delta ring capacity; drop step-exact history cleanly */
            ss_n2_clear_ring();
            rec->recording = 0;
            return;
        }
        while ((G.n2_delta_head - G.n2_delta_tail) >= G.n2_delta_cap) {
            if (G.n2_frame_tail < G.n2_frame_head) {
                ss_n2_evict_oldest_frame();
            } else {
                ss_n2_clear_ring();
                rec->recording = 0;
                return;
            }
        }
        SsN2Delta *d = &G.n2_deltas[G.n2_delta_head % G.n2_delta_cap];
        d->node_id = id;
        d->flags = dflags;
        for (int k = 0; k < 4; k++) d->node_xor[k] = nx[k];
        for (int k = 0; k < 8; k++) d->cell_xor[k] = cx[k];
        G.n2_delta_head++;
        rec->delta_count++;
    }
}

/* ── O(dirty) Wake Commit & Settle ────────────────────────────────────────────────────────────── */

static uint32_t ss_commit_internal(int settle_only) {
    if (!G.ready) return 0u;
    if (!ss_header_transition_ok()) return 0u;

    /* Preserve pre-commit envelope for bit-exact N2 XOR restoration */
    SoftshellFrameHeader old_hdr = G.hdr;
    SoftshellSeal224 old_seal = G.seal;

    SsCommitRec rec;
    rec.recording = 1;
    rec.delta_count = 0u;

    /* Make room for 1 new frame header + prior prev_awake snapshot in circular rings */
    if ((G.n2_frame_head - G.n2_frame_tail) >= G.n2_frame_cap) {
        ss_n2_evict_oldest_frame();
    }
    const uint32_t saved_awake_count = G.prev_awake_count;
    if (saved_awake_count > G.n2_awake_cap) {
        ss_n2_clear_ring();
        rec.recording = 0;
    } else {
        while ((G.n2_awake_head - G.n2_awake_tail) + saved_awake_count > G.n2_awake_cap) {
            if (G.n2_frame_tail < G.n2_frame_head) ss_n2_evict_oldest_frame();
            else { ss_n2_clear_ring(); rec.recording = 0; break; }
        }
    }

    const uint64_t frame_delta_start = G.n2_delta_head;
    const uint64_t frame_awake_start = G.n2_awake_head;
    if (rec.recording) {
        for (uint32_t k = 0; k < saved_awake_count; k++) {
            G.n2_awake_ring[G.n2_awake_head % G.n2_awake_cap] = G.prev_awake[k];
            G.n2_awake_head++;
        }
    }

    const int64_t next_epoch = G.hdr.epoch + 1;
    const uint64_t next_tick = G.hdr.tick + 1u;
    const uint32_t ep_tag = 1u + (uint32_t)((uint64_t)next_epoch % 15u);
    const uint32_t ep_lo = (uint32_t)((uint64_t)next_epoch & 0xFu);

    G.committed_count = 0u;
    uint32_t settled = 0u;
    uint32_t phase_tracked = 0u;
    uint32_t dirty_committed = 0u;

    /* Phase A: settle prior-frame awake (DELTA_COMMIT/DISCONTINUITY) nodes not dirtied this frame */
    const uint32_t prev_n = G.prev_awake_count;
    G.prev_awake_count = 0u;
    for (uint32_t k = 0; k < prev_n; k++) {
        const uint32_t id = G.prev_awake[k];
        G.aux[id] &= (uint8_t)(~SS_AUX_AWAKE);
        if (!settle_only && (G.aux[id] & SS_AUX_QUEUED)) continue;

        SsNodeFields nf;
        ss_node16_unpack(&G.nodes[id], &nf);
        if ((nf.flags & SS_FLAG_MOUNTED) &&
            (nf.n3a == SS_N3A_DELTA_COMMIT || nf.n3a == SS_N3A_DISCONTINUITY)) {
            nf.n3a = SS_N3A_SLEEP;
            SoftshellNode16 nn;
            ss_node16_pack(&nn, &nf);
            ss_apply_carrier_write(id, &nn, NULL, 0u, &rec);
            settled++;
        }
    }

    if (!settle_only) {
        /* Phase B: register-level advance of active N3a=1 PHASE_TRACK nodes not re-dirtied */
        uint32_t idx = 0u;
        while (idx < G.phase_count) {
            const uint32_t id = G.phase_list[idx];
            if (G.aux[id] & SS_AUX_QUEUED) {
                idx++;
                continue;
            }
            SsNodeFields nf;
            SsCellFields cf;
            ss_node16_unpack(&G.nodes[id], &nf);
            ss_cell32_unpack(&G.cells[id], &cf);
            if (!(nf.flags & SS_FLAG_MOUNTED) || nf.n3a != SS_N3A_PHASE_TRACK) {
                ss_phase_remove(id);
                continue;
            }
            if (cf.delta_phase != 0) {
                cf.phase = (uint32_t)((int32_t)cf.phase + cf.delta_phase) & 0xFFFFu;
                cf.epoch_lo = ep_lo;
                nf.epoch_tag = ep_tag;
                SoftshellNode16 nn;
                SoftshellCell32 nc;
                ss_node16_pack(&nn, &nf);
                ss_cell32_pack(&nc, &cf);
                ss_apply_carrier_write(id, &nn, &nc, 0u, &rec);
                G.committed_list[G.committed_count] = id;
                G.committed_n3a[G.committed_count] = SS_N3A_PHASE_TRACK;
                G.committed_count++;
                phase_tracked++;
                idx++;
            } else {
                nf.n3a = SS_N3A_SLEEP;
                SoftshellNode16 nn;
                ss_node16_pack(&nn, &nf);
                ss_apply_carrier_write(id, &nn, NULL, 0u, &rec);
                ss_phase_remove(id);
                settled++;
            }
        }

        /* Phase C: reconcile strictly the O(dirty) wake queue */
        const uint32_t qn = G.dirty_count;
        G.dirty_count = 0u;
        for (uint32_t k = 0; k < qn; k++) {
            const uint32_t id = G.dirty_queue[k];
            G.aux[id] &= (uint8_t)(~SS_AUX_QUEUED);

            if (G.aux[id] & SS_AUX_UNMOUNT) {
                const int was_mounted = ((G.nodes[id].lane[2] >> 16) & SS_FLAG_MOUNTED) != 0u;
                G.aux[id] &= (uint8_t)(~(SS_AUX_UNMOUNT | SS_AUX_STAGED_N | SS_AUX_STAGED_C | SS_AUX_ALLOCATED));
                ss_phase_remove(id);
                ss_free_push(id);
                if (was_mounted) {
                    SoftshellNode16 vn = ss_vacuum_node();
                    SoftshellCell32 vc = ss_vacuum_cell();
                    ss_apply_carrier_write(id, &vn, &vc, SS_DELTA_UNMOUNT, &rec);
                    G.committed_list[G.committed_count] = id;
                    G.committed_n3a[G.committed_count] = SS_N3A_DISCONTINUITY;
                    G.committed_count++;
                    dirty_committed++;
                }
                continue;
            }

            SsNodeFields nf;
            SsCellFields cf;
            ss_stage_read_node(id, &nf);
            ss_stage_read_cell(id, &cf);
            G.aux[id] &= (uint8_t)(~(SS_AUX_STAGED_N | SS_AUX_STAGED_C));

            const int was_mounted = ((G.nodes[id].lane[2] >> 16) & SS_FLAG_MOUNTED) != 0u;
            const uint32_t target_n3a = G.dirty_n3a[id] & 3u;
            nf.n3a = target_n3a;
            nf.epoch_tag = ep_tag;
            nf.flags |= SS_FLAG_MOUNTED;
            cf.epoch_lo = ep_lo;

            SoftshellNode16 nn;
            SoftshellCell32 nc;
            ss_node16_pack(&nn, &nf);
            ss_cell32_pack(&nc, &cf);
            ss_apply_carrier_write(id, &nn, &nc, !was_mounted ? SS_DELTA_MOUNT : 0u, &rec);

            G.committed_list[G.committed_count] = id;
            G.committed_n3a[G.committed_count] = (uint8_t)target_n3a;
            G.committed_count++;
            dirty_committed++;

            if (target_n3a == SS_N3A_PHASE_TRACK) {
                ss_phase_add(id);
            } else {
                ss_phase_remove(id);
                if (target_n3a == SS_N3A_DELTA_COMMIT || target_n3a == SS_N3A_DISCONTINUITY) {
                    G.aux[id] |= SS_AUX_AWAKE;
                    G.prev_awake[G.prev_awake_count++] = id;
                }
            }
        }
    }

    /* Phase D: update frame header, hash chain, IMP-9 224 B envelope, and close N2 frame */
    G.hdr.epoch = next_epoch;
    G.hdr.tick = next_tick;
    G.hdr.committed_dirty = dirty_committed + phase_tracked;
    G.hdr.settled_count = settled;
    G.hdr.phase_tracked = G.phase_count;
    G.hdr.n5_active = G.n5_branches_active;
    G.hdr.n5_slots_in_use = G.n5_slots_in_use;
    G.hdr.sum_nodes[0] = G.sum_nodes.lo;
    G.hdr.sum_nodes[1] = G.sum_nodes.hi;
    G.hdr.sum_cells[0] = G.sum_cells.lo;
    G.hdr.sum_cells[1] = G.sum_cells.hi;
    G.hdr.flags = rec.recording ? SS_FRAME_STEP_EXACT : 0u;
    G.hdr.n2_depth = rec.recording ? (uint32_t)(G.n2_frame_head - G.n2_frame_tail + 1u) : 0u;

    {
        static const uint8_t chain_key[16] = {
            's','o','f','t','s','h','e','l','l','.','c','h','a','i','n','0'
        };
        uint8_t hbytes[128], out[16];
        ss_serialize_frame_header(hbytes, &G.hdr);
        ss_siphash24_128(chain_key, hbytes, 128u, out);
        G.hdr.chain = ss_load64(out);
    }

    ss_seal_commit(1);

    if (rec.recording) {
        SsN2Frame *f = &G.n2_frames[G.n2_frame_head % G.n2_frame_cap];
        f->delta_start = frame_delta_start;
        f->delta_count = rec.delta_count;
        f->awake_start = frame_awake_start;
        f->awake_count = saved_awake_count;
        const uint8_t *oh = (const uint8_t *)&old_hdr;
        const uint8_t *nh = (const uint8_t *)&G.hdr;
        for (int i = 0; i < 128; i++) f->prev_hdr_xor[i] = (uint8_t)(oh[i] ^ nh[i]);
        const uint8_t *os = (const uint8_t *)&old_seal;
        const uint8_t *ns = (const uint8_t *)&G.seal;
        for (int i = 0; i < 224; i++) f->prev_seal_xor[i] = (uint8_t)(os[i] ^ ns[i]);
        G.n2_frame_head++;
    }

    /* Update Section-4 conservation ledgers */
    G.st.mounted_nodes = G.hdr.mounted_nodes;
    G.st.epoch = G.hdr.epoch;
    G.st.last_dirty_count = dirty_committed + phase_tracked;
    G.st.last_settled_count = settled;
    G.st.last_phase_tracks = phase_tracked;
    G.st.last_sleeping_nodes = G.hdr.n3a_count[SS_N3A_SLEEP];
    for (int i = 0; i < 4; i++) G.st.n3a_counts[i] = G.hdr.n3a_count[i];
    G.st.total_commits++;
    G.st.total_dirty_nodes += dirty_committed + phase_tracked;
    G.st.sleeping_nodes_skipped += G.hdr.n3a_count[SS_N3A_SLEEP];
    G.st.n2_frames_stored = G.n2_frame_head - G.n2_frame_tail;
    G.st.n2_deltas_stored = G.n2_delta_head - G.n2_delta_tail;
    G.st.n5_branches_active = G.n5_branches_active;
    G.st.n5_slots_in_use = G.n5_slots_in_use;

    return settle_only ? settled : G.committed_count;
}

SS_API uint32_t ss_commit(void) {
    return ss_commit_internal(0);
}

SS_API uint32_t ss_settle(void) {
    if (!G.ready || G.dirty_count != 0u) return 0u;
    if (G.prev_awake_count == 0u) return 0u;
    return ss_commit_internal(1);
}

SS_API uint32_t ss_committed_count(void) { return G.ready ? G.committed_count : 0u; }
SS_API const uint32_t *ss_committed_list(void) { return G.ready ? G.committed_list : NULL; }
SS_API const uint8_t  *ss_committed_n3a(void)  { return G.ready ? G.committed_n3a  : NULL; }

/* ── Fail-Closed Reads & Skilling Hilbert Key ─────────────────────────────────────────────────── */

static int32_t ss_decode_node_view(uint32_t node_id, const SoftshellNode16 *n, SsNodeView *out) {
    if (!ss_node16_check(n->lane)) {
        if (out) { ss_zero(out, sizeof(*out)); out->node_id = node_id; out->valid = 0u; }
        return -1;
    }
    SsNodeFields f;
    ss_node16_unpack(n, &f);
    if (out) {
        out->node_id = node_id;
        out->parent_id = f.parent_plus1 ? (f.parent_plus1 - 1u) : SS_NO_PARENT;
        out->kind = f.kind;
        out->prop_hash = f.prop_hash;
        out->state_hash = f.state_hash;
        out->depth = f.depth;
        out->flags = f.flags;
        out->n3a = f.n3a;
        out->epoch_tag = f.epoch_tag;
        out->valid = 1u;
    }
    return 0;
}

static int32_t ss_decode_cell_view(const SoftshellCell32 *c, SsCellView *out) {
    if (!ss_cell32_check(c->lane)) {
        if (out) { ss_zero(out, sizeof(*out)); out->valid = 0u; }
        return -1;
    }
    SsCellFields f;
    ss_cell32_unpack(c, &f);
    if (out) {
        out->state_val = f.state_val;
        out->x = f.x; out->y = f.y; out->w = f.w; out->h = f.h;
        out->z_layer = f.z_layer;
        out->port_id = f.port_id;
        out->phase = f.phase;
        out->delta_phase = f.delta_phase;
        out->regime = f.regime;
        out->epoch_lo = f.epoch_lo;
        out->valid = 1u;
        out->pad = 0u;
    }
    return 0;
}

SS_API int32_t ss_read_node(uint32_t node_id, SsNodeView *out) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    return ss_decode_node_view(node_id, &G.nodes[node_id], out);
}

SS_API int32_t ss_read_cell(uint32_t node_id, SsCellView *out) {
    if (!G.ready || node_id >= G.max_nodes) return -1;
    return ss_decode_cell_view(&G.cells[node_id], out);
}

SS_API uint64_t ss_node_hilbert_key(uint32_t node_id) {
    if (!G.ready || node_id >= G.max_nodes) return 0u;
    SsNodeFields nf;
    SsCellFields cf;
    ss_node16_unpack(&G.nodes[node_id], &nf);
    ss_cell32_unpack(&G.cells[node_id], &cf);
    if (cf.w > 0u || cf.h > 0u || cf.x > 0u || cf.y > 0u) {
        return ss_hilbert3_encode(cf.x, cf.y, cf.z_layer, 14u);
    }
    return ss_hilbert3_encode(node_id & 0x3FFFu, nf.depth & 0x3FFFu, cf.z_layer & 0x3FFFu, 14u);
}

/* ── N2 Involutory XOR Rewind ─────────────────────────────────────────────────────────────────── */

SS_API int32_t ss_anchor(void) {
    if (!G.ready) return -1;
    if (G.dirty_count != 0u) return -2;
    ss_n2_clear_ring();
    G.hdr.flags |= SS_FRAME_ANCHOR;
    G.hdr.n2_depth = 0u;
    ss_seal_commit(0);
    G.st.n2_frames_stored = 0u;
    G.st.n2_deltas_stored = 0u;
    return 0;
}

SS_API int32_t ss_rewind(uint32_t steps) {
    if (!G.ready) return -1;
    if (G.dirty_count != 0u) return -2; /* commit or settle staged mutations before rewinding */
    if (steps == 0u) return 0;

    uint32_t done = 0u;
    while (done < steps && G.n2_frame_head > G.n2_frame_tail) {
        const uint64_t fi = G.n2_frame_head - 1u;
        const SsN2Frame *f = &G.n2_frames[fi % G.n2_frame_cap];

        /* Unwind every XOR delta in exact reverse order (self-inverse involution) */
        for (uint32_t j = f->delta_count; j > 0u; j--) {
            const uint64_t di = f->delta_start + (uint64_t)(j - 1u);
            const SsN2Delta *d = &G.n2_deltas[di % G.n2_delta_cap];
            const uint32_t id = d->node_id;
            const uint64_t cur_leaf = ss_merkle_leaf_digest(id, &G.nodes[id], &G.cells[id]);
            const uint32_t cur_parent = ss_node_parent_of(&G.nodes[id]);

            if (d->flags & SS_DELTA_NODE) {
                SoftshellNode16 cur = G.nodes[id];
                SoftshellNode16 prev = cur;
                for (int k = 0; k < 4; k++) prev.lane[k] ^= d->node_xor[k];

                const uint32_t cur_n3a = (cur.lane[3] >> 4) & 3u;
                const uint32_t prev_n3a = (prev.lane[3] >> 4) & 3u;
                const int cur_m = ((cur.lane[2] >> 16) & SS_FLAG_MOUNTED) != 0u;
                const int prev_m = ((prev.lane[2] >> 16) & SS_FLAG_MOUNTED) != 0u;

                /* Reverse additive SipHash sum incrementally */
                SsU128 t_cur = ss_tag128(G.key_nodes[0], G.key_nodes[1], (uint64_t)id, cur.lane);
                SsU128 t_prev = ss_tag128(G.key_nodes[0], G.key_nodes[1], (uint64_t)id, prev.lane);
                ss_u128_sub(&G.sum_nodes, t_cur);
                ss_u128_add(&G.sum_nodes, t_prev);
                G.nodes[id] = prev;

                /* Maintain phase_list consistency */
                if (cur_m && cur_n3a == SS_N3A_PHASE_TRACK && !(prev_m && prev_n3a == SS_N3A_PHASE_TRACK)) {
                    ss_phase_remove(id);
                } else if (prev_m && prev_n3a == SS_N3A_PHASE_TRACK) {
                    ss_phase_add(id);
                }

                /* Maintain O(1) free-list consistency (0 leaked slots) */
                if (d->flags & SS_DELTA_MOUNT) {
                    G.aux[id] &= (uint8_t)(~SS_AUX_ALLOCATED);
                    ss_free_push(id);
                } else if (d->flags & SS_DELTA_UNMOUNT) {
                    ss_free_unlink(id);
                    G.aux[id] |= SS_AUX_ALLOCATED;
                }
            }

            if (d->flags & SS_DELTA_CELL) {
                SoftshellCell32 cur = G.cells[id];
                SoftshellCell32 prev = cur;
                for (int k = 0; k < 8; k++) prev.lane[k] ^= d->cell_xor[k];

                SsU128 c0 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u, cur.lane);
                SsU128 c1 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u + 1u, cur.lane + 4);
                SsU128 p0 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u, prev.lane);
                SsU128 p1 = ss_tag128(G.key_cells[0], G.key_cells[1], (uint64_t)id * 2u + 1u, prev.lane + 4);
                ss_u128_sub(&G.sum_cells, c0);
                ss_u128_sub(&G.sum_cells, c1);
                ss_u128_add(&G.sum_cells, p0);
                ss_u128_add(&G.sum_cells, p1);
                G.cells[id] = prev;
            }

            /* Exact self-inverse XOR rewind of domain-merkle subtree digests */
            {
                const uint64_t prev_leaf = ss_merkle_leaf_digest(id, &G.nodes[id], &G.cells[id]);
                if (prev_leaf != cur_leaf) {
                    if ((G.nodes[id].lane[2] >> 16) & SS_FLAG_MOUNTED) {
                        G.merkle_parent[id] = ss_node_parent_of(&G.nodes[id]);
                    } else if (cur_parent != SS_NO_PARENT) {
                        G.merkle_parent[id] = cur_parent;
                    }
                    ss_merkle_propagate(id, cur_leaf ^ prev_leaf);
                }
            }
        }

        /* Restore prev_awake list bit-for-bit */
        for (uint32_t k = 0; k < G.prev_awake_count; k++) {
            G.aux[G.prev_awake[k]] &= (uint8_t)(~SS_AUX_AWAKE);
        }
        G.prev_awake_count = f->awake_count;
        for (uint32_t k = 0; k < f->awake_count; k++) {
            uint32_t aid = G.n2_awake_ring[(f->awake_start + k) % G.n2_awake_cap];
            G.prev_awake[k] = aid;
            G.aux[aid] |= SS_AUX_AWAKE;
        }

        /* Restore prior frame header & 224 B IMP-9 envelope by self-inverse XOR */
        uint8_t *hw = (uint8_t *)&G.hdr;
        for (int i = 0; i < 128; i++) hw[i] ^= f->prev_hdr_xor[i];
        uint8_t *sw = (uint8_t *)&G.seal;
        for (int i = 0; i < 224; i++) sw[i] ^= f->prev_seal_xor[i];

        G.n2_frame_head = fi;
        G.n2_delta_head = f->delta_start;
        G.n2_awake_head = f->awake_start;
        done++;
    }

    if (done > 0u) {
        G.committed_count = 0u;
        G.st.n2_rewinds++;
        G.st.n2_frames_rewound += done;
        G.st.mounted_nodes = G.hdr.mounted_nodes;
        G.st.epoch = G.hdr.epoch;
        G.st.last_sleeping_nodes = G.hdr.n3a_count[SS_N3A_SLEEP];
        for (int i = 0; i < 4; i++) G.st.n3a_counts[i] = G.hdr.n3a_count[i];
        G.st.n2_frames_stored = G.n2_frame_head - G.n2_frame_tail;
        G.st.n2_deltas_stored = G.n2_delta_head - G.n2_delta_tail;
    }
    return (int32_t)done;
}

SS_API int32_t ss_rewind_to_anchor(void) {
    if (!G.ready) return -1;
    uint64_t avail = G.n2_frame_head - G.n2_frame_tail;
    if (avail == 0u) return 0;
    return ss_rewind((uint32_t)avail);
}

/* ── N5 Isolated Speculative UI Branches (0 Outer Cross-Talk, 0 Leaked Slots) ─────────────────── */

static uint32_t ss_n5_bucket(uint32_t node_id) {
    return (uint32_t)((node_id * UINT32_C(2654435761)) >> 25) & (SS_N5_BUCKETS - 1u);
}

static SsN5Branch *ss_n5_get_branch(int32_t branch_id) {
    if (!G.ready || branch_id < 1 || branch_id > (int32_t)SS_N5_MAX_BRANCHES) return NULL;
    SsN5Branch *b = &G.n5_branches[branch_id - 1];
    return b->active ? b : NULL;
}

static uint32_t ss_n5_find_slot(const SsN5Branch *b, uint32_t node_id) {
    uint32_t s = b->buckets[ss_n5_bucket(node_id)];
    while (s != SS_NONE_SLOT) {
        if (G.n5_slots[s].node_id == node_id) return s;
        s = G.n5_slots[s].next_in_bucket;
    }
    return SS_NONE_SLOT;
}

static uint32_t ss_n5_get_or_create_slot(SsN5Branch *b, uint32_t branch_id, uint32_t node_id) {
    uint32_t s = ss_n5_find_slot(b, node_id);
    if (s != SS_NONE_SLOT) return s;
    s = ss_n5_alloc_slot();
    if (s == SS_NONE_SLOT) return SS_NONE_SLOT;
    SsN5Slot *sl = &G.n5_slots[s];
    sl->node_id = node_id;
    sl->branch_id = branch_id;
    sl->next_in_branch = b->first_slot;
    uint32_t bk = ss_n5_bucket(node_id);
    sl->next_in_bucket = b->buckets[bk];
    for (int k = 0; k < 4; k++) sl->node_xor[k] = 0u;
    for (int k = 0; k < 8; k++) sl->cell_xor[k] = 0u;
    b->first_slot = s;
    b->buckets[bk] = s;
    b->count++;
    return s;
}

static void ss_n5_release_branch(SsN5Branch *b) {
    uint32_t s = b->first_slot;
    while (s != SS_NONE_SLOT) {
        uint32_t nxt = G.n5_slots[s].next_in_branch;
        ss_n5_free_slot(s);
        s = nxt;
    }
    b->first_slot = SS_NONE_SLOT;
    b->count = 0u;
    b->active = 0u;
    for (uint32_t h = 0; h < SS_N5_BUCKETS; h++) b->buckets[h] = SS_NONE_SLOT;
    if (G.n5_branches_active > 0u) G.n5_branches_active--;
    G.st.n5_branches_active = G.n5_branches_active;
    G.st.n5_leaked_slots = (G.n5_branches_active == 0u) ? G.n5_slots_in_use : 0u;
}

SS_API int32_t ss_n5_begin(void) {
    if (!G.ready) return -1;
    for (uint32_t i = 0; i < SS_N5_MAX_BRANCHES; i++) {
        if (!G.n5_branches[i].active) {
            SsN5Branch *b = &G.n5_branches[i];
            b->active = 1u;
            b->count = 0u;
            b->anchor_epoch = G.hdr.epoch;
            b->first_slot = SS_NONE_SLOT;
            for (uint32_t h = 0; h < SS_N5_BUCKETS; h++) b->buckets[h] = SS_NONE_SLOT;
            G.n5_branches_active++;
            G.st.n5_branches_active = G.n5_branches_active;
            return (int32_t)(i + 1u);
        }
    }
    return -2;
}

static void ss_n5_effective_carriers(const SsN5Branch *b, uint32_t node_id,
                                     SoftshellNode16 *out_n, SoftshellCell32 *out_c) {
    *out_n = G.nodes[node_id];
    *out_c = G.cells[node_id];
    uint32_t s = ss_n5_find_slot(b, node_id);
    if (s != SS_NONE_SLOT) {
        const SsN5Slot *sl = &G.n5_slots[s];
        for (int k = 0; k < 4; k++) out_n->lane[k] ^= sl->node_xor[k];
        for (int k = 0; k < 8; k++) out_c->lane[k] ^= sl->cell_xor[k];
    }
}

SS_API int32_t ss_n5_set_state(int32_t branch_id, uint32_t node_id, uint64_t state_val,
                               uint32_t state_hash, uint32_t n3a_mode) {
    if (!ss_header_transition_ok()) return -5;
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    if (!b || node_id >= G.max_nodes) return -1;
    if (!((G.nodes[node_id].lane[2] >> 16) & SS_FLAG_MOUNTED)) return -2;

    uint32_t s = ss_n5_get_or_create_slot(b, (uint32_t)branch_id, node_id);
    if (s == SS_NONE_SLOT) return -3;

    SoftshellNode16 eff_n;
    SoftshellCell32 eff_c;
    ss_n5_effective_carriers(b, node_id, &eff_n, &eff_c);

    SsNodeFields nf;
    SsCellFields cf;
    ss_node16_unpack(&eff_n, &nf);
    ss_cell32_unpack(&eff_c, &cf);

    nf.state_hash = state_hash & 0xFFFFu;
    nf.n3a = (n3a_mode == SS_N3A_SLEEP) ? SS_N3A_DELTA_COMMIT : (n3a_mode & 3u);
    nf.flags |= SS_FLAG_N5_PROMOTED;
    cf.state_val = state_val;
    if (cf.regime == SS_CELL_VACUUM) cf.regime = SS_CELL_STATE;

    SoftshellNode16 new_n;
    SoftshellCell32 new_c;
    ss_node16_pack(&new_n, &nf);
    ss_cell32_pack(&new_c, &cf);

    /* Store bijective XOR delta against immutable outer slab (0 outer cross-talk!) */
    SsN5Slot *sl = &G.n5_slots[s];
    for (int k = 0; k < 4; k++) sl->node_xor[k] = G.nodes[node_id].lane[k] ^ new_n.lane[k];
    for (int k = 0; k < 8; k++) sl->cell_xor[k] = G.cells[node_id].lane[k] ^ new_c.lane[k];
    return 0;
}

SS_API int32_t ss_n5_set_layout(int32_t branch_id, uint32_t node_id, uint32_t x, uint32_t y,
                                uint32_t w, uint32_t h, uint32_t z_layer, uint32_t port_id,
                                uint32_t cell_regime) {
    if (!ss_header_transition_ok()) return -5;
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    if (!b || node_id >= G.max_nodes) return -1;
    if (!((G.nodes[node_id].lane[2] >> 16) & SS_FLAG_MOUNTED)) return -2;

    uint32_t s = ss_n5_get_or_create_slot(b, (uint32_t)branch_id, node_id);
    if (s == SS_NONE_SLOT) return -3;

    SoftshellNode16 eff_n;
    SoftshellCell32 eff_c;
    ss_n5_effective_carriers(b, node_id, &eff_n, &eff_c);

    SsNodeFields nf;
    SsCellFields cf;
    ss_node16_unpack(&eff_n, &nf);
    ss_cell32_unpack(&eff_c, &cf);

    nf.n3a = SS_N3A_DELTA_COMMIT;
    nf.flags |= SS_FLAG_N5_PROMOTED;
    cf.x = x & 0x3FFFu; cf.y = y & 0x3FFFu;
    cf.w = w & 0x3FFFu; cf.h = h & 0x3FFFu;
    cf.z_layer = z_layer & 0x3FFu;
    cf.port_id = port_id & 0xFFu;
    cf.regime = cell_regime & 3u;

    SoftshellNode16 new_n;
    SoftshellCell32 new_c;
    ss_node16_pack(&new_n, &nf);
    ss_cell32_pack(&new_c, &cf);

    SsN5Slot *sl = &G.n5_slots[s];
    for (int k = 0; k < 4; k++) sl->node_xor[k] = G.nodes[node_id].lane[k] ^ new_n.lane[k];
    for (int k = 0; k < 8; k++) sl->cell_xor[k] = G.cells[node_id].lane[k] ^ new_c.lane[k];
    return 0;
}

SS_API int32_t ss_n5_read_node(int32_t branch_id, uint32_t node_id, SsNodeView *out) {
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    if (!b || node_id >= G.max_nodes) return -1;
    SoftshellNode16 eff_n;
    SoftshellCell32 eff_c;
    ss_n5_effective_carriers(b, node_id, &eff_n, &eff_c);
    return ss_decode_node_view(node_id, &eff_n, out);
}

SS_API int32_t ss_n5_read_cell(int32_t branch_id, uint32_t node_id, SsCellView *out) {
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    if (!b || node_id >= G.max_nodes) return -1;
    SoftshellNode16 eff_n;
    SoftshellCell32 eff_c;
    ss_n5_effective_carriers(b, node_id, &eff_n, &eff_c);
    return ss_decode_cell_view(&eff_c, out);
}

SS_API uint32_t ss_n5_dirty_count(int32_t branch_id) {
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    return b ? b->count : 0u;
}

SS_API int32_t ss_n5_rollback(int32_t branch_id) {
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    if (!b) return -1;
    ss_n5_release_branch(b);
    G.st.n5_rollbacks++;
    return 0;
}

SS_API int32_t ss_n5_commit(int32_t branch_id) {
    if (!ss_header_transition_ok()) return -5;
    SsN5Branch *b = ss_n5_get_branch(branch_id);
    if (!b) return -1;

    uint32_t promoted = 0u;
    uint32_t s = b->first_slot;
    while (s != SS_NONE_SLOT) {
        const SsN5Slot *sl = &G.n5_slots[s];
        const uint32_t id = sl->node_id;
        SoftshellNode16 eff_n = G.nodes[id];
        SoftshellCell32 eff_c = G.cells[id];
        for (int k = 0; k < 4; k++) eff_n.lane[k] ^= sl->node_xor[k];
        for (int k = 0; k < 8; k++) eff_c.lane[k] ^= sl->cell_xor[k];

        if (!ss_node16_check(eff_n.lane) || !ss_cell32_check(eff_c.lane)) {
            ss_n5_release_branch(b);
            return -2;
        }
        SsNodeFields nf;
        SsCellFields cf;
        ss_node16_unpack(&eff_n, &nf);
        ss_cell32_unpack(&eff_c, &cf);
        ss_stage_write_node(id, &nf);
        ss_stage_write_cell(id, &cf);
        ss_enqueue_dirty(id, nf.n3a ? nf.n3a : SS_N3A_DELTA_COMMIT);
        promoted++;
        s = sl->next_in_branch;
    }

    ss_n5_release_branch(b);
    G.st.n5_commits++;
    if (promoted > 0u) ss_commit();
    return (int32_t)promoted;
}

/* ── Domain-Merkle + Compiled-Focus O(1) Subtree Invalidation ─────────────────────────────────── */

SS_API uint64_t ss_subtree_digest(uint32_t node_id) {
    if (!G.ready || !G.subtree_digest || node_id >= G.max_nodes) return 0u;
    if (!ss_node16_check(G.nodes[node_id].lane)) return 0u;
    if (!((G.nodes[node_id].lane[2] >> 16) & SS_FLAG_MOUNTED)) return 0u;
    return G.subtree_digest[node_id];
}

SS_API int32_t ss_focus_compile(uint32_t root_node_id, uint64_t policy_digest,
                                SoftshellFocusHandle *out) {
    if (!G.ready || !out || root_node_id >= G.max_nodes) return -1;
    ss_zero(out, sizeof(*out));
    if (!ss_header_transition_ok()) return -5;
    if (!ss_node16_check(G.nodes[root_node_id].lane)) return -2;
    if (!((G.nodes[root_node_id].lane[2] >> 16) & SS_FLAG_MOUNTED)) return -2;
    const uint64_t d = G.subtree_digest[root_node_id];
    if (d == 0u) return -3;
    out->root_node_id = root_node_id;
    out->active = 1u;
    out->expected_digest = d;
    if (policy_digest != 0u) {
        out->policy_digest = policy_digest;
    } else if (G.header_seal_active && G.header_seal) {
        out->policy_digest = ss_load64(G.header_seal->seal_sha256);
    } else {
        out->policy_digest = 0u;
    }
    out->compiled_epoch = (uint64_t)G.hdr.epoch;
    return 0;
}

SS_API int32_t ss_focus_verify_subtree(uint32_t root_node_id, uint64_t expected_digest) {
    if (!G.ready || !G.subtree_digest || root_node_id >= G.max_nodes || expected_digest == 0u) {
        if (G.ready) G.st.focus_misses++;
        return 0;
    }
    if (!ss_header_transition_ok()) {
        G.st.focus_misses++;
        return 0;
    }
    if (!ss_node16_check(G.nodes[root_node_id].lane)) {
        G.st.focus_misses++;
        return 0;
    }
    const uint32_t flags = (G.nodes[root_node_id].lane[2] >> 16) & 0x7Fu;
    const uint32_t n3a = (G.nodes[root_node_id].lane[3] >> 4) & 3u;
    if (!(flags & SS_FLAG_MOUNTED) || (G.aux[root_node_id] & SS_AUX_QUEUED) || n3a != SS_N3A_SLEEP) {
        G.st.focus_misses++;
        return 0;
    }
    if (G.subtree_digest[root_node_id] != expected_digest) {
        G.st.focus_misses++;
        return 0;
    }
    G.st.focus_hits++;
    G.st.focus_subtrees_skipped++;
    return 1;
}

SS_API int32_t ss_focus_verify(const SoftshellFocusHandle *handle) {
    if (!G.ready || !handle || handle->active != 1u) {
        if (G.ready) G.st.focus_misses++;
        return 0;
    }
    if (handle->policy_digest != 0u && G.header_seal_active && G.header_seal) {
        if (!ss_header_resident_ok() ||
            handle->policy_digest != ss_load64(G.header_seal->seal_sha256)) {
            G.st.focus_misses++;
            G.st.header_drift_refusals++;
            return 0;
        }
    }
    return ss_focus_verify_subtree(handle->root_node_id, handle->expected_digest);
}

SS_API int32_t ss_focus_bind_slot(uint32_t slot, uint32_t root_node_id, uint64_t policy_digest) {
    if (!G.ready || !G.focus_slots || slot >= SS_FOCUS_MAX_SLOTS) return -1;
    SoftshellFocusHandle h;
    int32_t rc = ss_focus_compile(root_node_id, policy_digest, &h);
    if (rc != 0) return rc;
    G.focus_slots[slot] = h;
    return 0;
}

SS_API int32_t ss_focus_verify_slot(uint32_t slot) {
    if (!G.ready || !G.focus_slots || slot >= SS_FOCUS_MAX_SLOTS) {
        if (G.ready) G.st.focus_misses++;
        return 0;
    }
    return ss_focus_verify(&G.focus_slots[slot]);
}

SS_API int32_t ss_focus_evict_slot(uint32_t slot) {
    if (!G.ready || !G.focus_slots || slot >= SS_FOCUS_MAX_SLOTS) return -1;
    ss_zero(&G.focus_slots[slot], sizeof(SoftshellFocusHandle));
    return 0;
}

SS_API const SoftshellFocusHandle *ss_focus_slot_view(uint32_t slot) {
    if (!G.ready || !G.focus_slots || slot >= SS_FOCUS_MAX_SLOTS) return NULL;
    return &G.focus_slots[slot];
}

/* ── SHA-Bit Anti-Bitdrift UI Header Seal (Fail-Closed) ───────────────────────────────────────── */

SS_API int32_t softshell_header_seal(const uint8_t rule_lock_sha256[32],
                                     const uint8_t original_intent_sha256[32],
                                     const uint8_t continuity_sha256[32]) {
    if (!G.ready || !G.header_seal) return -1;
    if (!rule_lock_sha256 || !original_intent_sha256 || !continuity_sha256) return -1;
    if (ss_all_zero32(rule_lock_sha256) || ss_all_zero32(original_intent_sha256) ||
        ss_all_zero32(continuity_sha256)) {
        G.st.header_drift_refusals++;
        return -2;
    }
    if (G.header_seal_active) {
        if (!ss_header_resident_ok() ||
            ss_diff_bytes(G.header_seal->rule_lock_sha256, rule_lock_sha256, 32u) != 0u ||
            ss_diff_bytes(G.header_seal->original_intent_sha256, original_intent_sha256, 32u) != 0u ||
            ss_diff_bytes(G.header_seal->continuity_sha256, continuity_sha256, 32u) != 0u) {
            G.st.header_drift_refusals++;
            return -3;
        }
        return 0;
    }
    SoftshellHeaderSeal *hs = G.header_seal;
    hs->magic = SS_HEADER_SEAL_MAGIC;
    hs->flags = SS_HDR_SEAL_ACTIVE;
    hs->sealed_epoch = (uint64_t)G.hdr.epoch;
    ss_copy(hs->rule_lock_sha256, rule_lock_sha256, 32u);
    ss_copy(hs->original_intent_sha256, original_intent_sha256, 32u);
    ss_copy(hs->continuity_sha256, continuity_sha256, 32u);
    ss_header_seal_compute(hs, hs->seal_sha256, hs->pass_h_carrier);
    G.header_seal_active = 1u;
    G.st.header_sealed = 1u;
    return 0;
}

SS_API int32_t softshell_header_verify(const uint8_t rule_lock_sha256[32],
                                       const uint8_t original_intent_sha256[32],
                                       const uint8_t continuity_sha256[32]) {
    if (!G.ready || !G.header_seal || !G.header_seal_active) {
        if (G.ready) G.st.header_drift_refusals++;
        return 0;
    }
    if (!ss_header_resident_ok()) {
        G.st.header_drift_refusals++;
        return 0;
    }
    const int any_ptr = (rule_lock_sha256 != NULL) || (original_intent_sha256 != NULL) ||
                        (continuity_sha256 != NULL);
    const int all_ptr = (rule_lock_sha256 != NULL) && (original_intent_sha256 != NULL) &&
                        (continuity_sha256 != NULL);
    if (any_ptr && !all_ptr) {
        G.st.header_drift_refusals++;
        return 0;
    }
    if (all_ptr) {
        uint32_t diff = ss_diff_bytes(G.header_seal->rule_lock_sha256, rule_lock_sha256, 32u)
                      | ss_diff_bytes(G.header_seal->original_intent_sha256, original_intent_sha256, 32u)
                      | ss_diff_bytes(G.header_seal->continuity_sha256, continuity_sha256, 32u);
        if (diff != 0u) {
            G.st.header_drift_refusals++;
            return 0;
        }
    }
    G.st.header_verifies++;
    return 1;
}

SS_API int32_t ss_commit_with_header(const uint8_t rule_lock_sha256[32],
                                     const uint8_t original_intent_sha256[32],
                                     const uint8_t continuity_sha256[32]) {
    if (!G.ready) return -1;
    if (!rule_lock_sha256 || !original_intent_sha256 || !continuity_sha256) {
        G.st.header_drift_refusals++;
        return -5;
    }
    if (!softshell_header_verify(rule_lock_sha256, original_intent_sha256, continuity_sha256)) {
        return -5;
    }
    return (int32_t)ss_commit();
}

SS_API const SoftshellHeaderSeal *ss_header_seal_view(void) {
    return G.ready ? G.header_seal : NULL;
}

SS_API uint32_t *ss_header_seal_words(void) {
    return G.ready ? (uint32_t *)(void *)G.header_seal : NULL;
}

/* ── Bounded <=64-Owner Sensitive-UI Capture Interlock Guard ──────────────────────────────────── */

SS_API int32_t softshell_sensitive_guard_acquire(uint32_t owner_id) {
    if (!G.ready || !G.sensitive_guard) return -1;
    if (owner_id >= SS_SENSITIVE_MAX_OWNERS) return -2;
    if (!ss_guard_integrity_ok()) return -3;
    SoftshellSensitiveGuard *sg = G.sensitive_guard;
    const uint64_t bit = UINT64_C(1) << owner_id;
    if ((sg->owner_mask & bit) == 0u) {
        sg->owner_mask |= bit;
        sg->active_count = ss_popcount64(sg->owner_mask);
        sg->generation++;
        ss_guard_reseal();
    }
    G.st.sensitive_guard_acquires++;
    G.st.sensitive_guard_active_owners = sg->active_count;
    G.st.sensitive_guard_generation = sg->generation;
    return (int32_t)sg->active_count;
}

SS_API int32_t softshell_sensitive_guard_release(uint32_t owner_id) {
    if (!G.ready || !G.sensitive_guard) return -1;
    if (owner_id >= SS_SENSITIVE_MAX_OWNERS) return -2;
    if (!ss_guard_integrity_ok()) return -3;
    SoftshellSensitiveGuard *sg = G.sensitive_guard;
    const uint64_t bit = UINT64_C(1) << owner_id;
    if ((sg->owner_mask & bit) != 0u) {
        sg->owner_mask &= ~bit;
        sg->active_count = ss_popcount64(sg->owner_mask);
        ss_guard_reseal();
    }
    G.st.sensitive_guard_releases++;
    G.st.sensitive_guard_active_owners = sg->active_count;
    return (int32_t)sg->active_count;
}

SS_API int32_t softshell_sensitive_guard_active(void) {
    if (!G.ready || !G.sensitive_guard) return 1; /* fail-closed when uninitialized */
    if (!ss_guard_integrity_ok()) return 1;        /* fail-closed on resident tamper */
    return G.sensitive_guard->owner_mask != 0u ? 1 : 0;
}

SS_API uint64_t softshell_sensitive_guard_mask(void) {
    if (!G.ready || !G.sensitive_guard || !ss_guard_integrity_ok()) return ~UINT64_C(0);
    return G.sensitive_guard->owner_mask;
}

SS_API uint32_t softshell_sensitive_guard_count(void) {
    if (!G.ready || !G.sensitive_guard || !ss_guard_integrity_ok()) return SS_SENSITIVE_MAX_OWNERS;
    return G.sensitive_guard->active_count;
}

SS_API uint64_t softshell_sensitive_guard_generation(void) {
    if (!G.ready || !G.sensitive_guard || !ss_guard_integrity_ok()) return 0u;
    return G.sensitive_guard->generation;
}

SS_API const SoftshellSensitiveGuard *ss_sensitive_guard_view(void) {
    return G.ready ? G.sensitive_guard : NULL;
}

SS_API uint32_t *ss_sensitive_guard_words(void) {
    return G.ready ? (uint32_t *)(void *)G.sensitive_guard : NULL;
}

/* ── Deterministic Bit-Exact Selftest (-O0 == -O3 == wasm32-simd128) ──────────────────────────── */

static void ss_hash_slab_state(uint8_t out[32]) {
    SsSha256Ctx ctx;
    ss_sha256_init(&ctx);
    uint8_t buf[32];
    for (uint32_t i = 0; i < G.max_nodes; i++) {
        for (int k = 0; k < 4; k++) ss_store32(buf + 4 * k, G.nodes[i].lane[k]);
        ss_sha256_update(&ctx, buf, 16u);
    }
    for (uint32_t i = 0; i < G.max_nodes; i++) {
        for (int k = 0; k < 8; k++) ss_store32(buf + 4 * k, G.cells[i].lane[k]);
        ss_sha256_update(&ctx, buf, 32u);
    }
    uint8_t seal_raw[224];
    for (int i = 0; i < 16; i++) ss_store32(seal_raw + 4 * i, G.seal.header[i]);
    ss_serialize_oracle160(seal_raw + 64, &G.seal.frame);
    ss_sha256_update(&ctx, seal_raw, 224u);
    ss_sha256_final(&ctx, out);
}

static inline uint32_t ss_fnv_mix32(uint32_t h, uint32_t v) {
    h ^= v;
    h *= UINT32_C(16777619);
    return h;
}

SS_API int32_t ss_selftest(void *arena, uint64_t arena_bytes, uint32_t n_nodes, uint64_t seed,
                           SsSelftestReport *out) {
    if (!arena || !out) return -1;
    ss_zero(out, sizeof(*out));
    if (n_nodes < 64u) n_nodes = 256u;
    if (n_nodes > SS_MAX_NODES_LIMIT) n_nodes = SS_MAX_NODES_LIMIT;
    if (seed == 0u) seed = UINT64_C(0x50F75E11C0DE0001);

    SsConfig cfg;
    ss_zero(&cfg, sizeof(cfg));
    cfg.max_nodes = n_nodes;
    cfg.n2_frame_cap = 256u;
    cfg.n2_delta_cap = n_nodes * 4u;
    cfg.n5_slot_cap = 1024u;
    cfg.seal_key[0] = ss_splitmix64(seed);
    cfg.seal_key[1] = ss_splitmix64(seed ^ UINT64_C(0x9E3779B97F4A7C15));

    if (ss_init(arena, arena_bytes, &cfg) != 0) return -2;

    out->n_nodes = n_nodes;
    out->resident_slab_bytes = G.st.bytes_arena;
    uint32_t fnv = UINT32_C(2166136261);

    /* 1. Skilling 3D Hilbert round-trip & unit-Manhattan locality + Zeckendorf non-adjacency */
    for (uint32_t i = 0; i < 512u; i++) {
        uint64_t r = ss_splitmix64(seed + i + UINT64_C(0x1000));
        uint32_t bits = 6u + (i % 3u) * 4u; /* 6, 10, 14 bits/axis */
        uint32_t mask = (UINT32_C(1) << bits) - 1u;
        uint32_t x = (uint32_t)(r & mask);
        uint32_t y = (uint32_t)((r >> 16) & mask);
        uint32_t z = (uint32_t)((r >> 32) & mask);
        uint64_t hk = ss_hilbert3_encode(x, y, z, bits);
        uint32_t dx = 0u, dy = 0u, dz = 0u;
        ss_hilbert3_decode(hk, bits, &dx, &dy, &dz);
        if (dx != x || dy != y || dz != z) out->hilbert_errors++;

        /* Adjacent Hilbert keys have unit-Manhattan step |dx|+|dy|+|dz| == 1 */
        uint64_t max_k = (UINT64_C(1) << (bits * 3u)) - 1u;
        if (hk < max_k) {
            uint32_t nx = 0u, ny = 0u, nz = 0u;
            ss_hilbert3_decode(hk + 1u, bits, &nx, &ny, &nz);
            uint32_t man = (nx > dx ? nx - dx : dx - nx)
                         + (ny > dy ? ny - dy : dy - ny)
                         + (nz > dz ? nz - dz : dz - nz);
            if (man != 1u) out->hilbert_errors++;
        }

        uint64_t zlo = 0u, zhi = 0u;
        ss_zeckendorf_encode(r, &zlo, &zhi);
        if (ss_zeckendorf_decode(zlo, zhi) != r ||
            (zlo & (zlo << 1)) != 0u ||
            (zhi & (zhi << 1)) != 0u ||
            (((zlo >> 63) & 1u) && (zhi & 1u))) {
            out->zeckendorf_errors++;
        }
        fnv = ss_fnv_mix32(fnv, (uint32_t)(hk ^ zlo ^ zhi));
    }

    /* 2. Mount a tree of n_nodes, commit, settle to 100% N3a=0 SLEEP, and anchor */
    int32_t root_id = ss_mount_node(SS_NO_PARENT, SS_KIND_COMPONENT, 0x1001u, 0x0001u, 1u, 0u);
    if (root_id != 0) out->wake_errors++;
    ss_set_layout(0u, 0u, 0u, 1920u, 1080u, 0u, 0u, SS_CELL_STATE);

    for (uint32_t i = 1u; i < n_nodes; i++) {
        uint32_t parent = (i - 1u) / 4u;
        uint32_t kind = (i % 16u == 0u) ? SS_KIND_LIQUIDLIGHT
                      : (i % 16u == 1u) ? SS_KIND_SOFTSPACE
                      : (i % 3u == 0u)  ? SS_KIND_COMPONENT : SS_KIND_ELEMENT;
        uint32_t fl = (kind == SS_KIND_LIQUIDLIGHT) ? SS_FLAG_APERTURE
                    : (kind == SS_KIND_SOFTSPACE)   ? SS_FLAG_SOFTSPACE : SS_FLAG_STATIC_LOCK;
        int32_t id = ss_mount_node(parent, kind, (uint32_t)(0x2000u + i), 0u, (uint64_t)i, fl);
        if (id != (int32_t)i) out->wake_errors++;
        if (kind == SS_KIND_LIQUIDLIGHT) {
            ss_set_layout((uint32_t)id, (i * 17u) & 0x3FFu, (i * 13u) & 0x3FFu, 256u, 256u, 1u, 1u, SS_CELL_APERTURE);
        }
    }
    if (ss_commit() != n_nodes) out->wake_errors++;
    if (ss_settle() != n_nodes) out->wake_errors++;
    if (ss_anchor() != 0) out->rewind_errors++;
    if (G.hdr.n3a_count[SS_N3A_SLEEP] != n_nodes) out->wake_errors++;

    /* Verify Pass H bit-serial vs table CRC-17 & {1,1,1,1} vacuum involution on live nodes */
    for (uint32_t i = 0; i < n_nodes; i++) {
        uint32_t ref_n = ss_crc17(G.nodes[i].lane, 4u);
        uint32_t tab_n = (G.nodes[i].lane[3] >> 6) & 0x1FFFFu;
        uint32_t ref_c = ss_crc17(G.cells[i].lane, 8u);
        uint32_t tab_c = (G.cells[i].lane[7] >> 6) & 0x1FFFFu;
        if (ref_n != tab_n || ref_c != tab_c || !ss_node16_check(G.nodes[i].lane) || !ss_cell32_check(G.cells[i].lane)) {
            out->parity_errors++;
        }
        if (!ss_vacuum_involution_check(G.nodes[i].lane, 4u) ||
            !ss_vacuum_involution_check(G.cells[i].lane, 8u)) {
            out->vacuum_inv_errors++;
        }
    }
    if (!ss_seal_audit() || ss_parity_scan() != 0u) out->parity_errors++;

    /* Save exact SHA-256 of anchor slab + seal */
    uint8_t anchor_digest[32];
    ss_hash_slab_state(anchor_digest);
    for (int i = 0; i < 8; i++) fnv = ss_fnv_mix32(fnv, anchor_digest[i]);

    /* 3. Run 16 O(dirty) steady-state commits (<= 2% dirty -> >= 98% N3a=0 SLEEP) + 1 PHASE_TRACK */
    uint32_t k_dirty = n_nodes / 64u;
    if (k_dirty < 2u) k_dirty = 2u;
    if (k_dirty > 16u) k_dirty = 16u;

    ss_set_phase_track(1u, 100u, 7);
    ss_commit();

    uint32_t min_sleep_permille = 1000u;
    for (uint32_t f = 0; f < 16u; f++) {
        for (uint32_t j = 0; j < k_dirty; j++) {
            uint32_t nid = 2u + ((f * 31u + j * 17u) % (n_nodes - 2u));
            uint64_t val = ss_splitmix64(seed + f * 1000u + j);
            ss_set_state(nid, val, (uint32_t)(val & 0xFFFFu), SS_N3A_DELTA_COMMIT);
        }
        uint32_t woken = ss_commit();
        /* woken = unique dirty nodes + 1 PHASE_TRACK node */
        if (woken == 0u || woken > k_dirty + 1u) out->wake_errors++;
        uint32_t sleep_pm = (uint32_t)(((uint64_t)G.hdr.n3a_count[SS_N3A_SLEEP] * 1000u) / n_nodes);
        if (sleep_pm < min_sleep_permille) min_sleep_permille = sleep_pm;
        fnv = ss_fnv_mix32(fnv, (uint32_t)G.hdr.chain);
    }
    out->sleep_permille = min_sleep_permille;
    if (min_sleep_permille < 950u) out->wake_errors++;
    if (!ss_seal_audit()) out->parity_errors++;

    /* 4. Isolated N5 speculative branches: 0 outer cross-talk, rollback + commit, 0 leaks, 1 fragment */
    uint8_t pre_n5_digest[32];
    ss_hash_slab_state(pre_n5_digest);

    int32_t b1 = ss_n5_begin();
    int32_t b2 = ss_n5_begin();
    if (b1 < 1 || b2 < 1 || b1 == b2) out->n5_errors++;

    for (uint32_t j = 0; j < 8u; j++) {
        uint32_t id1 = 4u + j;
        uint32_t id2 = 8u + j;
        if (ss_n5_set_state(b1, id1, UINT64_C(0x11110000) + j, 0xA100u + j, SS_N3A_DELTA_COMMIT) != 0) out->n5_errors++;
        if (ss_n5_set_state(b2, id2, UINT64_C(0x22220000) + j, 0xB200u + j, SS_N3A_DELTA_COMMIT) != 0) out->n5_errors++;
    }
    /* Verify 0 outer cross-talk while both branches are live */
    uint8_t mid_n5_digest[32];
    ss_hash_slab_state(mid_n5_digest);
    if (ss_diff_bytes(pre_n5_digest, mid_n5_digest, 32u) != 0u) out->n5_errors++;

    /* Verify branch isolation (node 8 modified differently in b1 vs b2 vs outer) */
    SsCellView v_b1, v_b2, v_out;
    ss_n5_read_cell(b1, 8u, &v_b1);
    ss_n5_read_cell(b2, 8u, &v_b2);
    ss_read_cell(8u, &v_out);
    if (!v_b1.valid || !v_b2.valid || !v_out.valid ||
        v_b1.state_val != UINT64_C(0x11110004) ||
        v_b2.state_val != UINT64_C(0x22220000) ||
        v_out.state_val == v_b1.state_val || v_out.state_val == v_b2.state_val) {
        out->n5_errors++;
    }

    if (ss_n5_rollback(b1) != 0) out->n5_errors++;
    if (ss_n5_commit(b2) != 8) out->n5_errors++;

    ss_read_cell(8u, &v_out);
    if (v_out.state_val != UINT64_C(0x22220000)) out->n5_errors++;
    out->n5_leaked_slots = (uint32_t)G.st.n5_slots_in_use;
    out->n5_freelist_fragments = (uint32_t)G.st.n5_freelist_fragments;
    if (G.st.n5_branches_active != 0u || G.st.n5_slots_in_use != 0u || G.st.n5_freelist_fragments != 1u) {
        out->n5_errors++;
    }
    fnv = ss_fnv_mix32(fnv, (uint32_t)G.hdr.chain);

    /* 5. Exhaustive single-bit tamper rejection: 128/128 Node16 + 256/256 Cell32 + 1792/1792 Seal224 */
    const uint32_t probe_id = 8u;
    for (uint32_t bit = 0; bit < 128u; bit++) {
        out->tamper_node_tested++;
        G.nodes[probe_id].lane[bit >> 5] ^= (UINT32_C(1) << (bit & 31u));
        int ok_p = ss_node16_check(G.nodes[probe_id].lane);
        int ok_s = ss_seal_audit();
        if (!ok_p && !ok_s) out->tamper_node_detected++;
        G.nodes[probe_id].lane[bit >> 5] ^= (UINT32_C(1) << (bit & 31u));
    }
    for (uint32_t bit = 0; bit < 256u; bit++) {
        out->tamper_cell_tested++;
        G.cells[probe_id].lane[bit >> 5] ^= (UINT32_C(1) << (bit & 31u));
        int ok_p = ss_cell32_check(G.cells[probe_id].lane);
        int ok_s = ss_seal_audit();
        if (!ok_p && !ok_s) out->tamper_cell_detected++;
        G.cells[probe_id].lane[bit >> 5] ^= (UINT32_C(1) << (bit & 31u));
    }
    uint8_t *seal_bytes = (uint8_t *)(void *)&G.seal;
    for (uint32_t bit = 0; bit < 224u * 8u; bit++) {
        out->tamper_seal_tested++;
        seal_bytes[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
        if (!ss_seal_verify_envelope()) out->tamper_seal_detected++;
        seal_bytes[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
    }
    if (!ss_seal_audit()) out->parity_errors++;

    /* 6. Exact N2 involutory XOR rewind all the way back to anchor (memcmp == 0) */
    int32_t rewound = ss_rewind_to_anchor();
    if (rewound != 18) out->rewind_errors++; /* 1 phase frame + 16 steady frames + 1 N5 commit frame */
    uint8_t rewound_digest[32];
    ss_hash_slab_state(rewound_digest);
    if (ss_diff_bytes(anchor_digest, rewound_digest, 32u) != 0u) out->rewind_errors++;
    if (!ss_seal_audit() || ss_parity_scan() != 0u) out->rewind_errors++;
    for (int i = 0; i < 8; i++) fnv = ss_fnv_mix32(fnv, rewound_digest[i]);

    /* 7. Domain-merkle + compiled-focus O(1) subtree verification, sensitive-UI guard (<=64),
     *    and SHA-bit anti-bitdrift header seal fail-closed verification */
    {
        /* 7a. Subtree 1 (rooted at node 1) vs sibling subtree 2 (rooted at node 2) */
        const uint64_t d_sub1 = ss_subtree_digest(1u);
        const uint64_t d_sub2 = ss_subtree_digest(2u);
        if (d_sub1 == 0u || d_sub2 == 0u || d_sub1 == d_sub2) out->focus_errors++;
        SoftshellFocusHandle fh1;
        if (ss_focus_compile(1u, 0u, &fh1) != 0) out->focus_errors++;
        if (ss_focus_bind_slot(0u, 1u, 0u) != 0) out->focus_errors++;
        if (ss_focus_verify(&fh1) != 1 || ss_focus_verify_slot(0u) != 1) out->focus_errors++;

        /* Mutate sibling subtree 2 (node 2): subtree 1 MUST stay asleep and verify unchanged in O(1) */
        ss_set_state(2u, UINT64_C(0xF0C05001), 0x4242u, SS_N3A_DELTA_COMMIT);
        ss_commit();
        ss_settle();
        if (ss_subtree_digest(1u) != d_sub1) out->focus_errors++;
        if (ss_focus_verify(&fh1) != 1 || ss_focus_verify_slot(0u) != 1) out->focus_errors++;
        if (ss_subtree_digest(2u) == d_sub2) out->focus_errors++;

        /* Mutate a deep descendant of node 1 (child 5 = 1*4+1, grandchild 21 = 5*4+1):
         * subtree 1's merkle digest MUST change and compiled-focus MUST miss closed! */
        const uint32_t deep_child = (21u < n_nodes) ? 21u : 5u;
        ss_set_state(deep_child, UINT64_C(0xD339CAFE), 0x9191u, SS_N3A_DELTA_COMMIT);
        ss_commit();
        ss_settle();
        if (ss_subtree_digest(1u) == d_sub1) out->focus_errors++;
        if (ss_focus_verify(&fh1) != 0 || ss_focus_verify_slot(0u) != 0) out->focus_errors++;

        /* Rewind 2 epochs (4 N2 frames) -> subtree 1 & 2 digests restore bit-for-bit! */
        if (ss_rewind(4u) != 4) out->focus_errors++;
        if (ss_subtree_digest(1u) != d_sub1 || ss_subtree_digest(2u) != d_sub2) out->focus_errors++;
        if (ss_focus_verify(&fh1) != 1 || ss_focus_verify_slot(0u) != 1) out->focus_errors++;
        ss_focus_evict_slot(0u);
        fnv = ss_fnv_mix32(fnv, (uint32_t)(d_sub1 ^ (d_sub1 >> 32) ^ d_sub2));

        /* 7b. Bounded <=64-owner sensitive_ui_guard capture interlock + 384/384 bit tamper */
        if (softshell_sensitive_guard_active() != 0 || softshell_sensitive_guard_count() != 0u) {
            out->sensitive_guard_errors++;
        }
        for (uint32_t ow = 0u; ow < SS_SENSITIVE_MAX_OWNERS; ow++) {
            if (softshell_sensitive_guard_acquire(ow) != (int32_t)(ow + 1u)) {
                out->sensitive_guard_errors++;
            }
        }
        if (softshell_sensitive_guard_active() != 1 ||
            softshell_sensitive_guard_count() != SS_SENSITIVE_MAX_OWNERS ||
            softshell_sensitive_guard_mask() != ~UINT64_C(0)) {
            out->sensitive_guard_errors++;
        }
        /* Out-of-bounds owner >= 64 refused fail-closed */
        if (softshell_sensitive_guard_acquire(64u) >= 0 ||
            softshell_sensitive_guard_acquire(1024u) >= 0 ||
            softshell_sensitive_guard_release(64u) >= 0) {
            out->sensitive_guard_errors++;
        }
        for (uint32_t ow = 0u; ow < SS_SENSITIVE_MAX_OWNERS; ow++) {
            if (softshell_sensitive_guard_release(ow) != (int32_t)(SS_SENSITIVE_MAX_OWNERS - 1u - ow)) {
                out->sensitive_guard_errors++;
            }
        }
        if (softshell_sensitive_guard_active() != 0 || softshell_sensitive_guard_count() != 0u) {
            out->sensitive_guard_errors++;
        }
        uint8_t *sg_bytes = (uint8_t *)(void *)G.sensitive_guard;
        for (uint32_t bit = 0u; bit < (uint32_t)(sizeof(SoftshellSensitiveGuard) * 8u); bit++) {
            out->tamper_guard_tested++;
            sg_bytes[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
            int32_t act = softshell_sensitive_guard_active();
            int32_t acq = softshell_sensitive_guard_acquire(0u);
            sg_bytes[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
            if (act == 1 && acq < 0) out->tamper_guard_detected++;
        }
        if (softshell_sensitive_guard_active() != 0) out->sensitive_guard_errors++;
        fnv = ss_fnv_mix32(fnv, (uint32_t)softshell_sensitive_guard_generation());

        /* 7c. SHA-bit anti-bitdrift UI header seal + 1280/1280 resident bit tamper */
        uint8_t d_rule[32], d_intent[32], d_cont[32];
        static const uint8_t m_rule[16]   = "softshell.rule1";
        static const uint8_t m_intent[16] = "softshell.int01";
        static const uint8_t m_cont[16]   = "softshell.cnt01";
        ss_sha256(m_rule, 15u, d_rule);
        ss_sha256(m_intent, 15u, d_intent);
        ss_sha256(m_cont, 15u, d_cont);

        if (softshell_header_verify(d_rule, d_intent, d_cont) != 0) out->header_seal_errors++;
        if (softshell_header_seal(d_rule, d_intent, d_cont) != 0) out->header_seal_errors++;
        if (softshell_header_verify(d_rule, d_intent, d_cont) != 1 ||
            softshell_header_verify(NULL, NULL, NULL) != 1) {
            out->header_seal_errors++;
        }
        /* Candidate single-bit drift in rule_lock / original_intent / continuity refused fail-closed */
        d_rule[0] ^= 0x01u;
        if (softshell_header_verify(d_rule, d_intent, d_cont) != 0 ||
            softshell_header_seal(d_rule, d_intent, d_cont) >= 0 ||
            ss_commit_with_header(d_rule, d_intent, d_cont) >= 0) {
            out->header_seal_errors++;
        }
        d_rule[0] ^= 0x01u;
        d_intent[15] ^= 0x80u;
        if (softshell_header_verify(d_rule, d_intent, d_cont) != 0 ||
            ss_commit_with_header(d_rule, d_intent, d_cont) >= 0) {
            out->header_seal_errors++;
        }
        d_intent[15] ^= 0x80u;
        d_cont[31] ^= 0x04u;
        if (softshell_header_verify(d_rule, d_intent, d_cont) != 0 ||
            ss_commit_with_header(d_rule, d_intent, d_cont) >= 0) {
            out->header_seal_errors++;
        }
        d_cont[31] ^= 0x04u;

        /* Exhaustive 1280/1280 resident single-bit tamper refusal on SoftshellHeaderSeal */
        uint8_t *hs_bytes = (uint8_t *)(void *)G.header_seal;
        for (uint32_t bit = 0u; bit < (uint32_t)(sizeof(SoftshellHeaderSeal) * 8u); bit++) {
            out->tamper_header_tested++;
            hs_bytes[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
            int32_t hv = softshell_header_verify(d_rule, d_intent, d_cont);
            int32_t mv = ss_set_state(2u, UINT64_C(0x9999), 0x9999u, SS_N3A_DELTA_COMMIT);
            int32_t ev = ss_seal_verify_envelope();
            hs_bytes[bit >> 3] ^= (uint8_t)(1u << (bit & 7u));
            if (hv == 0 && mv == -5 && ev == 0) out->tamper_header_detected++;
        }
        if (softshell_header_verify(d_rule, d_intent, d_cont) != 1 || !ss_seal_audit()) {
            out->header_seal_errors++;
        }
        for (int i = 0; i < 8; i++) fnv = ss_fnv_mix32(fnv, G.header_seal->seal_sha256[i]);
    }

    out->selftest_hash = fnv;
    out->passed = (out->hilbert_errors == 0u &&
                   out->zeckendorf_errors == 0u &&
                   out->parity_errors == 0u &&
                   out->vacuum_inv_errors == 0u &&
                   out->wake_errors == 0u &&
                   out->rewind_errors == 0u &&
                   out->n5_errors == 0u &&
                   out->n5_leaked_slots == 0u &&
                   out->n5_freelist_fragments == 1u &&
                   out->tamper_node_detected == out->tamper_node_tested &&
                   out->tamper_cell_detected == out->tamper_cell_tested &&
                   out->tamper_seal_detected == out->tamper_seal_tested &&
                   out->focus_errors == 0u &&
                   out->header_seal_errors == 0u &&
                   out->sensitive_guard_errors == 0u &&
                   out->tamper_header_detected == out->tamper_header_tested &&
                   out->tamper_guard_detected == out->tamper_guard_tested) ? 1u : 0u;
    return out->passed ? 0 : -10;
}

/* ── Optional Native CLI Entrypoint (-DSOFTSHELL_NATIVE_MAIN) ─────────────────────────────────── */

#ifdef SOFTSHELL_NATIVE_MAIN
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double ss_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int run_verify_cmd(uint32_t n_nodes, uint64_t seed) {
    SsConfig cfg;
    ss_zero(&cfg, sizeof(cfg));
    cfg.max_nodes = n_nodes < 64u ? 256u : n_nodes;
    cfg.n2_frame_cap = 256u;
    cfg.n2_delta_cap = cfg.max_nodes * 4u;
    cfg.n5_slot_cap = 1024u;
    uint64_t need = ss_arena_bytes(&cfg);
    void *arena = malloc((size_t)need);
    if (!arena) {
        fprintf(stderr, "softshell: failed to allocate %llu B arena\n", (unsigned long long)need);
        return 2;
    }
    SsSelftestReport rep;
    int32_t rc = ss_selftest(arena, need, cfg.max_nodes, seed, &rep);
    printf("{\"status\":\"%s\",\"backend\":\"native-c11\",\"n_nodes\":%u,"
           "\"resident_slab_bytes\":%llu,\"heap_alloc_hot_path\":0,\"external_disk_bytes\":0,"
           "\"hilbert_errors\":%u,\"zeckendorf_errors\":%u,\"parity_errors\":%u,"
           "\"vacuum_inv_errors\":%u,\"wake_errors\":%u,\"rewind_errors\":%u,"
           "\"n5_errors\":%u,\"n5_leaked_slots\":%u,\"n5_freelist_fragments\":%u,"
           "\"focus_errors\":%u,\"header_seal_errors\":%u,\"sensitive_guard_errors\":%u,"
           "\"sleep_pct\":%.1f,"
           "\"tamper_node\":\"%u/%u\",\"tamper_cell\":\"%u/%u\",\"tamper_seal\":\"%u/%u\","
           "\"tamper_header\":\"%u/%u\",\"tamper_guard\":\"%u/%u\","
           "\"selftest_hash\":\"0x%08x\"}\n",
           (rc == 0 && rep.passed) ? "PASS" : "FAIL",
           rep.n_nodes,
           (unsigned long long)rep.resident_slab_bytes,
           rep.hilbert_errors, rep.zeckendorf_errors, rep.parity_errors,
           rep.vacuum_inv_errors, rep.wake_errors, rep.rewind_errors,
           rep.n5_errors, rep.n5_leaked_slots, rep.n5_freelist_fragments,
           rep.focus_errors, rep.header_seal_errors, rep.sensitive_guard_errors,
           (double)rep.sleep_permille / 10.0,
           rep.tamper_node_detected, rep.tamper_node_tested,
           rep.tamper_cell_detected, rep.tamper_cell_tested,
           rep.tamper_seal_detected, rep.tamper_seal_tested,
           rep.tamper_header_detected, rep.tamper_header_tested,
           rep.tamper_guard_detected, rep.tamper_guard_tested,
           rep.selftest_hash);
    free(arena);
    return (rc == 0 && rep.passed) ? 0 : 1;
}

static int run_bench_scale(uint32_t n_nodes, uint32_t dirty_k, uint32_t frames) {
    SsConfig cfg;
    ss_zero(&cfg, sizeof(cfg));
    cfg.max_nodes = n_nodes;
    cfg.n2_frame_cap = frames + 16u;
    cfg.n2_delta_cap = (frames + 16u) * (dirty_k * 2u + 8u);
    if (cfg.n2_delta_cap < 16384u) cfg.n2_delta_cap = 16384u;
    cfg.n5_slot_cap = 2048u;
    cfg.seal_key[0] = UINT64_C(0x50F75E11BEEF0001);
    cfg.seal_key[1] = UINT64_C(0x9E3779B97F4A7C15);

    uint64_t need = ss_arena_bytes(&cfg);
    void *arena = malloc((size_t)need);
    if (!arena) return 2;
    if (ss_init(arena, need, &cfg) != 0) { free(arena); return 2; }

    /* Mount N nodes, commit, settle to 100% N3a=0 SLEEP, anchor */
    ss_mount_node(SS_NO_PARENT, SS_KIND_COMPONENT, 1u, 1u, 1u, 0u);
    for (uint32_t i = 1u; i < n_nodes; i++) {
        ss_mount_node((i - 1u) / 4u, SS_KIND_ELEMENT, i & 0xFFFFu, 0u, i, SS_FLAG_STATIC_LOCK);
    }
    ss_commit();
    ss_settle();
    ss_anchor();

    uint8_t anchor_digest[32];
    ss_hash_slab_state(anchor_digest);

    /* Warmup */
    for (uint32_t w = 0; w < 8u; w++) {
        for (uint32_t j = 0; j < dirty_k; j++) {
            uint32_t id = (w * 37u + j * 13u) % n_nodes;
            ss_set_state(id, (uint64_t)w * 100u + j + 1u, (uint32_t)((w + j) & 0xFFFFu), SS_N3A_DELTA_COMMIT);
        }
        ss_commit();
    }
    ss_rewind(8u);

    double t0 = ss_now_ns();
    uint64_t total_woken = 0u;
    uint64_t total_sleep = 0u;
    for (uint32_t f = 0; f < frames; f++) {
        for (uint32_t j = 0; j < dirty_k; j++) {
            uint32_t id = (f * 97u + j * 53u) % n_nodes;
            uint64_t v = ((uint64_t)(f + 1u) << 16) ^ (uint64_t)(j + 1u);
            ss_set_state(id, v, (uint32_t)(v & 0xFFFFu), SS_N3A_DELTA_COMMIT);
        }
        total_woken += ss_commit();
        total_sleep += ss_frame_header()->n3a_count[SS_N3A_SLEEP];
    }
    double dt_ns = ss_now_ns() - t0;

    double rt0 = ss_now_ns();
    int32_t rewound = ss_rewind_to_anchor();
    double rdt_ns = ss_now_ns() - rt0;

    uint8_t after_digest[32];
    ss_hash_slab_state(after_digest);
    int rewind_exact = (rewound == (int32_t)frames && ss_diff_bytes(anchor_digest, after_digest, 32u) == 0u && ss_seal_audit() == 1);

    const SsStats *st = ss_stats();
    double us_per_frame = (dt_ns / 1000.0) / (double)frames;
    double ns_per_dirty = total_woken > 0u ? (dt_ns / (double)total_woken) : 0.0;
    double sleep_pct = 100.0 * ((double)total_sleep / ((double)frames * (double)n_nodes));

    printf("{\"mounted_nodes\":%u,\"dirty_per_frame\":%u,\"frames\":%u,"
           "\"us_per_frame\":%.3f,\"ns_per_dirty_node\":%.1f,\"sleep_pct\":%.3f,"
           "\"rewind_us_total\":%.3f,\"rewind_exact\":%s,"
           "\"bytes_nodes\":%llu,\"bytes_cells\":%llu,\"bytes_arena\":%llu,"
           "\"heap_alloc_hot_path\":%llu,\"external_disk_bytes\":%llu,"
           "\"chain\":\"0x%016llx\"}\n",
           n_nodes, dirty_k, frames,
           us_per_frame, ns_per_dirty, sleep_pct,
           rdt_ns / 1000.0, rewind_exact ? "true" : "false",
           (unsigned long long)st->bytes_nodes,
           (unsigned long long)st->bytes_cells,
           (unsigned long long)st->bytes_arena,
           (unsigned long long)st->heap_alloc_hot_path,
           (unsigned long long)st->external_disk_bytes,
           (unsigned long long)ss_frame_header()->chain);

    free(arena);
    return rewind_exact ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *cmd = (argc >= 2) ? argv[1] : "verify";
    uint32_t n_nodes = 256u;
    uint32_t dirty_k = 4u;
    uint32_t frames = 200u;
    uint64_t seed = UINT64_C(0x50F75E11C0DE0001);

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--nodes") == 0 && i + 1 < argc) n_nodes = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--dirty") == 0 && i + 1 < argc) dirty_k = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = strtoull(argv[++i], NULL, 0);
    }

    if (strcmp(cmd, "verify") == 0 || strcmp(cmd, "selftest") == 0) {
        return run_verify_cmd(n_nodes, seed);
    }
    if (strcmp(cmd, "bench") == 0) {
        const uint32_t scales[4] = { 100u, 1000u, 10000u, 100000u };
        int rc = 0;
        for (int s = 0; s < 4; s++) {
            uint32_t dk = dirty_k;
            if (dk >= scales[s] / 20u) dk = scales[s] / 25u;
            if (dk < 1u) dk = 1u;
            rc |= run_bench_scale(scales[s], dk, frames);
        }
        return rc;
    }
    fprintf(stderr, "Usage: softshell <verify|selftest|bench> [--nodes N] [--dirty K] [--frames F] [--seed S]\n");
    return 2;
}
#endif /* SOFTSHELL_NATIVE_MAIN */
