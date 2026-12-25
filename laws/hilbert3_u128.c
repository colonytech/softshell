#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "hilbert3_u128.inc"
#include "../src/softshell_core.c"

static uint64_t fnv64(uint64_t h, uint64_t v) {
    for (int i = 0; i < 8; i++) {
        h ^= (v >> (i * 8)) & 0xFFu;
        h *= 1099511628211ULL;
    }
    return h;
}

int main(void) {
    uint64_t digest = 1469598103934665603ULL;
    uint64_t rng = 0x534f46545348454cULL;

    for (uint32_t bits = 1u; bits <= 21u; bits++) {
        const uint32_t mask = (1u << bits) - 1u;
        for (int t = 0; t < 128; t++) {
            rng = ss_splitmix64(rng + ((uint64_t)bits << 16) + (uint64_t)t);
            const uint32_t qx = (t == 0) ? 0u : (t == 1) ? mask : ((uint32_t)rng & mask);
            const uint32_t qy = (t == 0) ? 0u : (t == 1) ? mask : ((uint32_t)(rng >> 21) & mask);
            const uint32_t qz = (t == 0) ? 0u : (t == 1) ? mask : ((uint32_t)(rng >> 42) & mask);

            ss_kernel w;
            memset(&w, 0, sizeof(w));
            w.x[0] = qx; w.x[1] = qy; w.x[2] = qz;
            const ss_kernel orig = w;

            ss_hilbert3(&w, (int64_t)bits);
            const uint64_t ref_k = ss_hilbert3_encode(qx, qy, qz, bits);
            if (w.key[0] != ref_k || w.x[0] != 0u || w.x[1] != 0u || w.x[2] != 0u) return 1;
            digest = fnv64(digest, w.key[0]);

            uint32_t dx = 0u, dy = 0u, dz = 0u;
            ss_hilbert3_decode(ref_k, bits, &dx, &dy, &dz);
            ss_hilbert3_back(&w, (int64_t)bits);
            if (w.key[0] != 0u || w.x[0] != qx || w.x[1] != qy || w.x[2] != qz ||
                dx != qx || dy != qy || dz != qz || memcmp(&w, &orig, sizeof(w)) != 0) return 2;
        }
    }

    /* 128-bit carry-exact addition/subtraction parity vs ss_u128_add / ss_u128_sub */
    ss_kernel acc;
    memset(&acc, 0, sizeof(acc));
    SsU128 ref = { UINT64_C(0xFFFFFFFFFFFFFFF0), UINT64_C(0x123456789ABCDEF0) };
    acc.lo[0] = ref.lo;
    acc.hi[0] = ref.hi;
    const ss_kernel acc_orig = acc;

    uint64_t hist_lo[256], hist_hi[256];
    for (int i = 0; i < 256; i++) {
        rng = ss_splitmix64(rng ^ (uint64_t)i);
        uint64_t blo = (i == 0) ? 0x20ULL : (i == 1) ? UINT64_MAX : rng;
        rng = ss_splitmix64(rng + 17ULL);
        uint64_t bhi = rng;
        hist_lo[i] = blo; hist_hi[i] = bhi;
        ss_u128_add(&ref, (SsU128){ blo, bhi });
        ss_add128(&acc, (int64_t)blo, (int64_t)bhi);
        if (acc.lo[0] != ref.lo || acc.hi[0] != ref.hi) {
            fprintf(stderr, "u128 add mismatch at %d\n", i);
            return 3;
        }
        digest = fnv64(digest, acc.lo[0] ^ acc.hi[0]);
    }
    for (int i = 255; i >= 0; i--) {
        ss_u128_sub(&ref, (SsU128){ hist_lo[i], hist_hi[i] });
        ss_add128_back(&acc, (int64_t)hist_lo[i], (int64_t)hist_hi[i]);
        if (acc.lo[0] != ref.lo || acc.hi[0] != ref.hi) {
            fprintf(stderr, "u128 sub mismatch at %d\n", i);
            return 4;
        }
    }
    if (memcmp(&acc, &acc_orig, sizeof(acc)) != 0) return 5;

    printf("%zu bytes, 2688 hilbert3 and 256 u128 vectors, %016" PRIx64 ", returned\n",
           sizeof(ss_kernel), digest);
    return 0;
}
