/*
 * bench_fixed_boundary.c — Independent Verification & Fixed-Boundary Scaling Suite for softshell
 *
 * Strict ISO C11:
 *   cc -O0 -std=c11 -Wall -Wextra -Werror -ffp-contract=off src/softshell_core.c tests/bench_fixed_boundary.c -lm -o tests/bench_fixed_boundary_o0
 *   cc -O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off src/softshell_core.c tests/bench_fixed_boundary.c -lm -o tests/bench_fixed_boundary_o3
 *
 * Verifies:
 *   1. Carrier sizes, Skilling 3D Hilbert bijection, Fibonacci Zeckendorf bijection,
 *      {1,1,1,1} XOR vacuum involution, and core deterministic selftest_hash.
 *   2. Fixed-boundary O(1) per-dirty-node reconciliation across N in {100, 1000, 10000, 100000}
 *      mounted reactive nodes with 0 hot-path heap allocations and 0 external disk writes.
 *   3. >95% N3a = 0 sleep ratio across steady UI frames at every N in {100, 1000, 10000, 100000}
 *      and 100% sleep on quiescent frames (0 dirty nodes reconciled).
 *   4. Exact N2 involutory XOR rewind (memcmp == 0 across node and cell slabs, restore_abs_err == 0.0).
 *   5. Isolated N5 speculative UI branches (0 outer cross-talk, 0 leaked slots, coalesced pool).
 *   6. 128/128 single-bit SoftshellNode16 tamper refusal (Pass H CRC-17 + fail-closed read + IMP-9),
 *      256/256 single-bit SoftshellCell32 tamper refusal, and 128/128 IMP-9 seal bit tamper refusal.
 */
#define _POSIX_C_SOURCE 200809L

#include "../src/softshell_core.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double ss_abs_d(double x) {
    return (x < 0.0) ? -x : x;
}

/* Pure C11 natural logarithm (zero -lm dependency for portable Linux/macOS builds). */
static double ss_ln_d(double x) {
    if (x <= 0.0) {
        return 0.0;
    }
    int k = 0;
    while (x >= 2.0) {
        x *= 0.5;
        k++;
    }
    while (x < 1.0) {
        x *= 2.0;
        k--;
    }
    double t = (x - 1.0) / (x + 1.0);
    double t2 = t * t;
    double term = t;
    double sum = 0.0;
    for (int i = 1; i <= 19; i += 2) {
        sum += term / (double)i;
        term *= t2;
    }
    return 2.0 * sum + (double)k * 0.69314718055994530942;
}

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    const double x = *(const double *)a;
    const double y = *(const double *)b;
    return (x > y) - (x < y);
}

static double percentile_sorted(const double *sorted, size_t n, double q) {
    if (n == 0) {
        return 0.0;
    }
    size_t idx = (size_t)(q * (double)(n - 1) + 0.5);
    if (idx >= n) {
        idx = n - 1;
    }
    return sorted[idx];
}

static uint64_t fnv1a64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

typedef struct {
    uint32_t n_mounted;
    uint32_t dirty_per_commit;
    uint64_t arena_bytes;
    uint64_t node_slab_bytes;
    uint64_t cell_slab_bytes;
    uint64_t sleeping_nodes;
    double   sleep_ratio;
    uint32_t quiescent_commits;
    uint64_t state_digest;
    double   p50_ns_per_dirty;
    double   p95_ns_per_dirty;
    double   mean_ns_per_dirty;
    int      pass_sleep;
    int      pass_zero_heap;
} RampPoint;

typedef struct {
    uint32_t total_checks;
    uint32_t failed_checks;
    uint32_t selftest_hash;
    uint64_t selftest_slab_bytes;
    uint32_t hilbert_checked;
    uint32_t hilbert_errors;
    uint32_t zeck_checked;
    uint32_t zeck_errors;
    uint32_t vacuum_errors;
    double   rewind_restore_abs_err;
    int      rewind_mid_memcmp;
    int      rewind_anchor_memcmp;
    uint64_t n5_leaked_slots;
    uint64_t n5_freelist_fragments;
    int      n5_outer_crosstalk;
    int      n5_promote_exact;
    uint32_t tamper_node128_detected;
    uint32_t tamper_cell256_detected;
    uint32_t tamper_seal128_detected;
    RampPoint ramp[4];
    double   p50_ratio_max_min;
    double   p50_log_slope;
} SuiteSummary;

static void record_check(SuiteSummary *sum, int ok, const char *label, int parity_only) {
    sum->total_checks++;
    if (!ok) {
        sum->failed_checks++;
    }
    if (parity_only) {
        printf("CHECK %s: %s\n", ok ? "PASS" : "FAIL", label);
    } else {
        printf("  [%s] %s\n", ok ? "ok" : "FAIL", label);
    }
}

static void run_primitives_and_selftest(SuiteSummary *sum, int parity_only) {
    record_check(sum, sizeof(SoftshellNode16) == 16u, "sizeof(SoftshellNode16) == 16", parity_only);
    record_check(sum, sizeof(SoftshellCell32) == 32u, "sizeof(SoftshellCell32) == 32", parity_only);
    record_check(sum, sizeof(SoftshellFrameHeader) == 128u, "sizeof(SoftshellFrameHeader) == 128", parity_only);
    record_check(sum, sizeof(SoftshellOracle160) == 160u, "sizeof(SoftshellOracle160) == 160", parity_only);
    record_check(sum, sizeof(SoftshellSeal224) == 224u, "sizeof(SoftshellSeal224) == 224", parity_only);
    record_check(sum, sizeof(SoftshellFocusHandle) == 32u, "sizeof(SoftshellFocusHandle) == 32", parity_only);
    record_check(sum, sizeof(SoftshellHeaderSeal) == 160u, "sizeof(SoftshellHeaderSeal) == 160", parity_only);
    record_check(sum, sizeof(SoftshellSensitiveGuard) == 48u, "sizeof(SoftshellSensitiveGuard) == 48", parity_only);

    uint32_t h_err = 0;
    uint32_t h_cnt = 0;
    uint64_t rng = UINT64_C(0x9E3779B97F4A7C15);
    for (uint32_t i = 0; i < 2048u; i++) {
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        uint64_t v = rng * UINT64_C(0x2545F4914F6CDD1D);
        uint32_t x = (uint32_t)(v & 0xFFFFu);
        uint32_t y = (uint32_t)((v >> 16) & 0xFFFFu);
        uint32_t z = (uint32_t)((v >> 32) & 0xFFFFu);
        uint64_t key = ss_hilbert3_encode(x, y, z, 16u);
        uint32_t dx = 0, dy = 0, dz = 0;
        ss_hilbert3_decode(key, 16u, &dx, &dy, &dz);
        if (dx != x || dy != y || dz != z) {
            h_err++;
        }
        h_cnt++;
    }
    sum->hilbert_checked = h_cnt;
    sum->hilbert_errors = h_err;
    record_check(sum, h_err == 0u, "Skilling 3D Hilbert 16-bit bijection (2048 vectors)", parity_only);

    uint32_t z_err = 0;
    uint32_t z_cnt = 0;
    for (uint32_t i = 0; i < 2048u; i++) {
        uint64_t val = (i < 64u) ? (uint64_t)i : ((uint64_t)i * UINT64_C(0x01000193) + (uint64_t)(i * 17u));
        uint64_t lo = 0, hi = 0;
        ss_zeckendorf_encode(val, &lo, &hi);
        uint64_t adj = (lo & (lo << 1)) | (hi & (hi << 1)) | (((lo >> 63) & 1ULL) & (hi & 1ULL));
        uint64_t dec = ss_zeckendorf_decode(lo, hi);
        if (adj != 0ULL || dec != val) {
            z_err++;
        }
        z_cnt++;
    }
    sum->zeck_checked = z_cnt;
    sum->zeck_errors = z_err;
    record_check(sum, z_err == 0u, "Fibonacci Zeckendorf non-adjacent bijection (2048 vectors)", parity_only);

    SsConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_nodes = 4096u;
    cfg.n2_frame_cap = 256u;
    cfg.n2_delta_cap = 16384u;
    cfg.n5_slot_cap = 4096u;
    uint64_t abytes = ss_arena_bytes(&cfg);
    void *arena = calloc(1u, (size_t)abytes);
    if (!arena) {
        record_check(sum, 0, "selftest arena allocation", parity_only);
        return;
    }

    SsSelftestReport rep;
    memset(&rep, 0, sizeof(rep));
    int32_t st_rc = ss_selftest(arena, abytes, 2048u, UINT64_C(0x50F758E11), &rep);
    sum->selftest_hash = rep.selftest_hash;
    sum->selftest_slab_bytes = rep.resident_slab_bytes;
    sum->vacuum_errors = rep.vacuum_inv_errors;

    record_check(
        sum,
        st_rc == 0 && rep.passed == 1u && rep.hilbert_errors == 0u && rep.zeckendorf_errors == 0u &&
            rep.parity_errors == 0u && rep.vacuum_inv_errors == 0u && rep.wake_errors == 0u &&
            rep.rewind_errors == 0u && rep.n5_errors == 0u && rep.n5_leaked_slots == 0u &&
            rep.focus_errors == 0u && rep.header_seal_errors == 0u && rep.sensitive_guard_errors == 0u &&
            rep.tamper_header_detected == rep.tamper_header_tested &&
            rep.tamper_guard_detected == rep.tamper_guard_tested,
        "ss_selftest deterministic core verification (including merkle-focus, header-seal, sensitive-guard)",
        parity_only
    );
    printf("TRANSCRIPT selftest_hash=0x%08" PRIx32 " resident_slab_bytes=%" PRIu64 " sleep_permille=%" PRIu32 "\n",
           rep.selftest_hash, rep.resident_slab_bytes, rep.sleep_permille);

    free(arena);
}

static void run_rewind_n5_and_tamper(SuiteSummary *sum, int parity_only) {
    const uint32_t max_nodes = 4096u;
    const uint32_t mounted_n = 2048u;
    SsConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_nodes = max_nodes;
    cfg.n2_frame_cap = 256u;
    cfg.n2_delta_cap = 32768u;
    cfg.n5_slot_cap = 8192u;

    uint64_t abytes = ss_arena_bytes(&cfg);
    void *arena = calloc(1u, (size_t)abytes);
    if (!arena || ss_init(arena, abytes, &cfg) != 0) {
        record_check(sum, 0, "ss_init for N2/N5/IMP-9 verification", parity_only);
        free(arena);
        return;
    }

    for (uint32_t i = 0; i < mounted_n; i++) {
        uint32_t parent = (i == 0u) ? SS_NO_PARENT : ((i - 1u) / 4u);
        uint32_t kind = (i % 5u == 0u) ? SS_KIND_COMPONENT :
                        (i % 5u == 1u) ? SS_KIND_ELEMENT :
                        (i % 5u == 2u) ? SS_KIND_TEXT :
                        (i % 5u == 3u) ? SS_KIND_SOFTSPACE : SS_KIND_LIQUIDLIGHT;
        uint32_t flags = SS_FLAG_MOUNTED | ((kind == SS_KIND_LIQUIDLIGHT) ? SS_FLAG_APERTURE : 0u) |
                         ((kind == SS_KIND_SOFTSPACE) ? SS_FLAG_SOFTSPACE : 0u);
        int32_t id = ss_mount_node(parent, kind, (i * 257u) & 0xFFFFu, (i * 131u) & 0xFFFFu,
                                   (uint64_t)i * UINT64_C(0x9E3779B9), flags);
        if (id < 0) {
            record_check(sum, 0, "mount initial tree", parity_only);
            free(arena);
            return;
        }
        ss_set_layout((uint32_t)id, (i * 7u) & 0x1FFFu, (i * 11u) & 0x1FFFu, 120u, 36u,
                      i & 0x7u, i & 0x3Fu,
                      (kind == SS_KIND_LIQUIDLIGHT) ? SS_CELL_APERTURE :
                      (kind == SS_KIND_SOFTSPACE) ? SS_CELL_PORT : SS_CELL_STATE);
    }
    ss_commit();
    ss_settle();

    record_check(sum, ss_vacuum_involution_check(ss_node_words(), max_nodes * 4u) != 0 &&
                      ss_vacuum_involution_check(ss_cell_words(), max_nodes * 8u) != 0,
                 "{1,1,1,1} single-XOR vacuum involution on live node and cell slabs", parity_only);

    /* Anchor and snapshot full slabs */
    int32_t anc_rc = ss_anchor();
    const size_t node_bytes = (size_t)max_nodes * sizeof(SoftshellNode16);
    const size_t cell_bytes = (size_t)max_nodes * sizeof(SoftshellCell32);
    uint32_t *anchor_nodes = (uint32_t *)malloc(node_bytes);
    uint32_t *anchor_cells = (uint32_t *)malloc(cell_bytes);
    uint32_t *mid_nodes = (uint32_t *)malloc(node_bytes);
    uint32_t *mid_cells = (uint32_t *)malloc(cell_bytes);
    uint64_t *anchor_vals = (uint64_t *)malloc((size_t)mounted_n * sizeof(uint64_t));

    memcpy(anchor_nodes, ss_node_words(), node_bytes);
    memcpy(anchor_cells, ss_cell_words(), cell_bytes);
    for (uint32_t i = 0; i < mounted_n; i++) {
        SsCellView cv;
        ss_read_cell(i, &cv);
        anchor_vals[i] = cv.state_val;
    }

    /* Advance 40 committed epochs */
    for (uint32_t step = 1u; step <= 40u; step++) {
        for (uint32_t j = 0; j < 16u; j++) {
            uint32_t target = (step * 73u + j * 127u) % mounted_n;
            uint64_t next_v = ((uint64_t)step << 32) ^ ((uint64_t)target * UINT64_C(0x517CC1B727220A95));
            ss_set_state(target, next_v, (uint32_t)(next_v & 0xFFFFu), SS_N3A_DELTA_COMMIT);
            if ((j & 3u) == 0u) {
                ss_set_layout(target, (step * 13u + j) & 0x1FFFu, (step * 5u + j) & 0x1FFFu,
                              160u + j, 48u + j, j & 7u, target & 0x3Fu, SS_CELL_APERTURE);
            }
        }
        ss_commit();
        ss_settle();
        if (step == 20u) {
            memcpy(mid_nodes, ss_node_words(), node_bytes);
            memcpy(mid_cells, ss_cell_words(), cell_bytes);
        }
    }

    /* Rewind 40 N2 frames (20 commit+settle epochs) to midpoint */
    int32_t rw_mid_rc = ss_rewind(40u);
    sum->rewind_mid_memcmp = (memcmp(mid_nodes, ss_node_words(), node_bytes) == 0 &&
                              memcmp(mid_cells, ss_cell_words(), cell_bytes) == 0) ? 0 : 1;
    record_check(sum, anc_rc == 0 && rw_mid_rc == 40 && sum->rewind_mid_memcmp == 0 && ss_seal_audit() != 0,
                 "N2 involutory 20-epoch (40-frame) midpoint rewind exact memcmp == 0", parity_only);

    /* Rewind remaining 40 N2 frames back to anchor */
    int32_t rw_anc_rc = ss_rewind_to_anchor();
    sum->rewind_anchor_memcmp = (memcmp(anchor_nodes, ss_node_words(), node_bytes) == 0 &&
                                 memcmp(anchor_cells, ss_cell_words(), cell_bytes) == 0) ? 0 : 1;
    double max_abs_err = 0.0;
    for (uint32_t i = 0; i < mounted_n; i++) {
        SsCellView cv;
        if (ss_read_cell(i, &cv) != 0 || cv.valid == 0u) {
            max_abs_err = 1.0;
            break;
        }
        double diff = (cv.state_val >= anchor_vals[i])
                          ? (double)(cv.state_val - anchor_vals[i])
                          : (double)(anchor_vals[i] - cv.state_val);
        if (diff > max_abs_err) {
            max_abs_err = diff;
        }
    }
    for (size_t w = 0; w < (size_t)max_nodes * 4u; w++) {
        float fa = 0.0f, fb = 0.0f;
        memcpy(&fa, &anchor_nodes[w], sizeof(float));
        memcpy(&fb, &ss_node_words()[w], sizeof(float));
        double err = ss_abs_d((double)fa - (double)fb);
        if (err > max_abs_err) {
            max_abs_err = err;
        }
    }
    sum->rewind_restore_abs_err = max_abs_err;
    record_check(sum, rw_anc_rc == 40 && sum->rewind_anchor_memcmp == 0 && max_abs_err == 0.0 &&
                      ss_seal_audit() != 0 && ss_parity_scan() == 0u,
                 "N2 involutory anchor rewind restore_abs_err == 0.0 and memcmp == 0", parity_only);

    /* N5 speculative isolated UI branches: concurrent isolation, stress rollback, and promotion */
    memcpy(anchor_nodes, ss_node_words(), node_bytes);
    memcpy(anchor_cells, ss_cell_words(), cell_bytes);

    int32_t b0 = ss_n5_begin();
    int32_t b1 = ss_n5_begin();
    int32_t b2 = ss_n5_begin();
    int crosstalk = 0;
    if (b0 < 0 || b1 < 0 || b2 < 0) {
        crosstalk = 1;
    } else {
        for (uint32_t k = 0; k < 128u; k++) {
            uint32_t nid = (k * 13u) % mounted_n;
            ss_n5_set_state(b0, nid, UINT64_C(0xB0000000) + k, (0xB000u + k) & 0xFFFFu, SS_N3A_DELTA_COMMIT);
            ss_n5_set_state(b1, nid, UINT64_C(0xB1000000) + k, (0xB100u + k) & 0xFFFFu, SS_N3A_DELTA_COMMIT);
            ss_n5_set_layout(b2, nid, 400u + k, 200u + k, 320u, 180u, 3u, 5u, SS_CELL_APERTURE);
        }
        SsCellView cv0, cv1, cv_outer;
        ss_n5_read_cell(b0, 0u, &cv0);
        ss_n5_read_cell(b1, 0u, &cv1);
        ss_read_cell(0u, &cv_outer);
        if (cv0.state_val != UINT64_C(0xB0000000) || cv1.state_val != UINT64_C(0xB1000000) ||
            cv_outer.state_val != anchor_vals[0]) {
            crosstalk = 1;
        }
        if (memcmp(anchor_nodes, ss_node_words(), node_bytes) != 0 ||
            memcmp(anchor_cells, ss_cell_words(), cell_bytes) != 0) {
            crosstalk = 1;
        }
        ss_n5_rollback(b1);
        ss_n5_rollback(b0);
        ss_n5_rollback(b2);
    }

    for (uint32_t cycle = 0; cycle < 24u; cycle++) {
        int32_t ba = ss_n5_begin();
        int32_t bb = ss_n5_begin();
        for (uint32_t k = 0; k < 48u; k++) {
            ss_n5_set_state(ba, (cycle * 19u + k) % mounted_n, UINT64_C(0xCAFE0000) + k, 0x1234u, SS_N3A_DELTA_COMMIT);
            ss_n5_set_state(bb, (cycle * 29u + k) % mounted_n, UINT64_C(0xBEEF0000) + k, 0x5678u, SS_N3A_DELTA_COMMIT);
        }
        ss_n5_rollback(ba);
        ss_n5_rollback(bb);
    }

    const SsStats *st_after_rb = ss_stats();
    sum->n5_outer_crosstalk = crosstalk;
    sum->n5_leaked_slots = st_after_rb->n5_leaked_slots + st_after_rb->n5_slots_in_use;
    sum->n5_freelist_fragments = st_after_rb->n5_freelist_fragments;
    record_check(
        sum,
        crosstalk == 0 && st_after_rb->n5_branches_active == 0u && st_after_rb->n5_slots_in_use == 0u &&
            st_after_rb->n5_leaked_slots == 0u && st_after_rb->n5_freelist_fragments <= 1u &&
            memcmp(anchor_nodes, ss_node_words(), node_bytes) == 0 &&
            memcmp(anchor_cells, ss_cell_words(), cell_bytes) == 0,
        "N5 speculative branches: 0 outer cross-talk, 0 leaked slots, coalesced pool",
        parity_only
    );

    int32_t bp = ss_n5_begin();
    ss_n5_set_state(bp, 7u, UINT64_C(0x7777777712345678), 0x7777u, SS_N3A_DELTA_COMMIT);
    int32_t bp_rc = ss_n5_commit(bp);
    ss_settle();
    SsCellView cv7;
    ss_read_cell(7u, &cv7);
    const SsStats *st_after_cm = ss_stats();
    sum->n5_promote_exact = (bp_rc == 1 && cv7.state_val == UINT64_C(0x7777777712345678) &&
                             st_after_cm->n5_slots_in_use == 0u && st_after_cm->n5_leaked_slots == 0u) ? 1 : 0;
    record_check(sum, sum->n5_promote_exact == 1 && ss_seal_audit() != 0,
                 "N5 speculative branch commit promotion exact with 0 leaked slots", parity_only);

    /* 128/128 single-bit SoftshellNode16 tamper refusal (negative_control / altered) */
    uint32_t *nwords = ss_node_words();
    uint32_t *target_node = &nwords[17u * 4u];
    uint32_t node128_det = 0;
    for (uint32_t bit = 0; bit < 128u; bit++) {
        uint32_t lane = bit >> 5u;
        uint32_t mask = UINT32_C(1) << (bit & 31u);
        target_node[lane] ^= mask;
        int32_t carrier_ok = ss_node16_check(target_node);
        SsNodeView nv;
        memset(&nv, 0, sizeof(nv));
        int32_t rd_rc = ss_read_node(17u, &nv);
        int32_t seal_ok = ss_seal_audit();
        target_node[lane] ^= mask;
        if (carrier_ok == 0 && (rd_rc != 0 || nv.valid == 0u) && seal_ok == 0) {
            node128_det++;
        }
    }
    sum->tamper_node128_detected = node128_det;
    record_check(sum, node128_det == 128u && ss_seal_audit() != 0,
                 "128/128 single-bit SoftshellNode16 alterations refused (Pass H + IMP-9)", parity_only);

    /* 256/256 single-bit SoftshellCell32 tamper refusal */
    uint32_t *cwords = ss_cell_words();
    uint32_t *target_cell = &cwords[17u * 8u];
    uint32_t cell256_det = 0;
    for (uint32_t bit = 0; bit < 256u; bit++) {
        uint32_t lane = bit >> 5u;
        uint32_t mask = UINT32_C(1) << (bit & 31u);
        target_cell[lane] ^= mask;
        int32_t carrier_ok = ss_cell32_check(target_cell);
        SsCellView cv;
        memset(&cv, 0, sizeof(cv));
        int32_t rd_rc = ss_read_cell(17u, &cv);
        int32_t seal_ok = ss_seal_audit();
        target_cell[lane] ^= mask;
        if (carrier_ok == 0 && (rd_rc != 0 || cv.valid == 0u) && seal_ok == 0) {
            cell256_det++;
        }
    }
    sum->tamper_cell256_detected = cell256_det;
    record_check(sum, cell256_det == 256u && ss_seal_audit() != 0,
                 "256/256 single-bit SoftshellCell32 alterations refused (Pass H + IMP-9)", parity_only);

    /* 128/128 single-bit IMP-9 envelope tamper refusal across header + oracle MAC */
    uint32_t *swords = ss_seal_words();
    uint32_t seal128_det = 0;
    for (uint32_t bit = 0; bit < 128u; bit++) {
        /* Test 64 bits in Pass H seal header + 64 bits in HWM1-ORACLE payload/MAC */
        uint32_t word_idx = (bit < 64u) ? (bit >> 5u) : (16u + ((bit - 64u) >> 5u) * 18u);
        uint32_t mask = UINT32_C(1) << (bit & 31u);
        swords[word_idx] ^= mask;
        int32_t env_ok = ss_seal_verify_envelope();
        swords[word_idx] ^= mask;
        if (env_ok == 0) {
            seal128_det++;
        }
    }
    sum->tamper_seal128_detected = seal128_det;
    record_check(sum, seal128_det == 128u && ss_seal_verify_envelope() != 0,
                 "128/128 single-bit IMP-9 224 B seal alterations refused", parity_only);

    printf("TRANSCRIPT rewind_mid=%d rewind_anchor=%d restore_abs_err=%.1f n5_leaks=%" PRIu64
           " tamper_node=%" PRIu32 "/128 tamper_cell=%" PRIu32 "/256 tamper_seal=%" PRIu32 "/128\n",
           sum->rewind_mid_memcmp, sum->rewind_anchor_memcmp, sum->rewind_restore_abs_err,
           sum->n5_leaked_slots, sum->tamper_node128_detected, sum->tamper_cell256_detected,
           sum->tamper_seal128_detected);

    free(anchor_vals);
    free(mid_cells);
    free(mid_nodes);
    free(anchor_cells);
    free(anchor_nodes);
    free(arena);
}

static void run_scaling_ramp(SuiteSummary *sum, int parity_only) {
    static const uint32_t N_VALUES[4] = {100u, 1000u, 10000u, 100000u};
    /*
     * Constant 4 dirty nodes per frame across every N in {100, 1000, 10000, 100000}:
     *   N = 100    ->   96 / 100    = 96.000% sleep (>95%)
     *   N = 1000   ->  996 / 1000   = 99.600% sleep (>95%)
     *   N = 10000  -> 9996 / 10000  = 99.960% sleep (>95%)
     *   N = 100000 -> 99996/ 100000 = 99.996% sleep (>95%)
     */
    const uint32_t dirty_k = 4u;
    const uint32_t det_frames = 32u;
    const uint32_t bench_samples = 85u;
    const uint32_t commits_per_sample = 32u; /* 128 dirty reconciliations per timed sample */

    for (size_t idx = 0; idx < 4u; idx++) {
        const uint32_t n_mount = N_VALUES[idx];
        RampPoint *rp = &sum->ramp[idx];
        memset(rp, 0, sizeof(*rp));
        rp->n_mounted = n_mount;
        rp->dirty_per_commit = dirty_k;

        SsConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.max_nodes = n_mount + 64u;
        cfg.n2_frame_cap = 256u;
        cfg.n2_delta_cap = 16384u;
        cfg.n5_slot_cap = 2048u;

        uint64_t abytes = ss_arena_bytes(&cfg);
        void *arena = calloc(1u, (size_t)abytes);
        if (!arena || ss_init(arena, abytes, &cfg) != 0) {
            record_check(sum, 0, "arena init in scaling ramp", parity_only);
            free(arena);
            return;
        }

        for (uint32_t i = 0; i < n_mount; i++) {
            uint32_t parent = (i == 0u) ? SS_NO_PARENT : ((i - 1u) / 4u);
            uint32_t kind = (i % 4u == 0u) ? SS_KIND_COMPONENT :
                            (i % 4u == 1u) ? SS_KIND_ELEMENT :
                            (i % 4u == 2u) ? SS_KIND_TEXT : SS_KIND_LIQUIDLIGHT;
            uint32_t flags = SS_FLAG_MOUNTED | ((kind == SS_KIND_LIQUIDLIGHT) ? SS_FLAG_APERTURE : SS_FLAG_STATIC_LOCK);
            ss_mount_node(parent, kind, (i * 17u + 3u) & 0xFFFFu, (i * 31u + 7u) & 0xFFFFu,
                          (uint64_t)i * UINT64_C(0x100001B3), flags);
        }
        ss_commit();
        ss_settle();

        /* Quiescent frame: 0 mutations -> 0 nodes committed, 100% sleeping */
        rp->quiescent_commits = ss_commit();

        /* Deterministic 32-frame steady UI pass (identical between -O0 and -O3) */
        uint64_t total_sleeping = 0;
        for (uint32_t f = 0; f < det_frames; f++) {
            for (uint32_t d = 0; d < dirty_k; d++) {
                uint32_t nid = ((f * 97u) + (d * 23u) + 1u) % n_mount;
                uint64_t val = ((uint64_t)(f + 1u) << 24) ^ (uint64_t)(nid * 131u + d);
                ss_set_state(nid, val, (uint32_t)(val & 0xFFFFu), SS_N3A_DELTA_COMMIT);
            }
            uint32_t committed = ss_commit();
            const SsStats *st = ss_stats();
            total_sleeping += (n_mount - committed);
            (void)st;
            ss_settle();
        }

        const SsStats *st_det = ss_stats();
        rp->arena_bytes = st_det->bytes_arena;
        rp->node_slab_bytes = st_det->bytes_nodes;
        rp->cell_slab_bytes = st_det->bytes_cells;
        rp->sleeping_nodes = total_sleeping / det_frames;
        rp->sleep_ratio = (double)rp->sleeping_nodes / (double)n_mount;
        rp->pass_sleep = (rp->sleep_ratio > 0.95 && rp->quiescent_commits == 0u) ? 1 : 0;
        rp->pass_zero_heap = (st_det->heap_alloc_hot_path == 0u && st_det->external_disk_bytes == 0u) ? 1 : 0;
        rp->state_digest = fnv1a64(ss_node_words(), (size_t)cfg.max_nodes * 16u) ^
                           fnv1a64(ss_cell_words(), (size_t)cfg.max_nodes * 32u);

        char msg[160];
        snprintf(msg, sizeof(msg),
                 "N=%" PRIu32 " steady UI >95%% N3a=0 sleep (%.3f%%) + 0-heap hot path + quiescent=0",
                 n_mount, rp->sleep_ratio * 100.0);
        record_check(sum, rp->pass_sleep == 1 && rp->pass_zero_heap == 1 && ss_seal_audit() != 0,
                     msg, parity_only);
        printf("TRANSCRIPT N=%" PRIu32 " sleeping=%" PRIu64 "/%" PRIu32 " digest=0x%016" PRIx64 " slab=%" PRIu64 "\n",
               n_mount, rp->sleeping_nodes, n_mount, rp->state_digest, rp->arena_bytes);

        if (!parity_only) {
            double *samples = (double *)malloc((size_t)bench_samples * sizeof(double));
            double total_ns = 0.0;
            uint64_t total_dirty_ops = 0;

            /* Warmup */
            for (uint32_t w = 0; w < 16u; w++) {
                for (uint32_t d = 0; d < dirty_k; d++) {
                    uint32_t nid = ((w * 53u) + (d * 19u)) % n_mount;
                    ss_set_state(nid, (uint64_t)(w * 17u + d), (uint32_t)(w + d), SS_N3A_DELTA_COMMIT);
                }
                ss_commit();
                ss_settle();
            }

            for (uint32_t s = 0; s < bench_samples; s++) {
                /* Best-of-3 replay per sample to suppress OS scheduler preemption noise */
                double best_batch_ns = 1e30;
                for (uint32_t rep = 0; rep < 3u; rep++) {
                    double t0 = now_ns();
                    for (uint32_t c = 0; c < commits_per_sample; c++) {
                        uint32_t epoch_seq = s * commits_per_sample + c;
                        for (uint32_t d = 0; d < dirty_k; d++) {
                            uint32_t nid = ((epoch_seq * 97u) + (d * 29u) + rep) % n_mount;
                            uint64_t val = ((uint64_t)epoch_seq << 16) ^ (uint64_t)(nid + d);
                            ss_set_state(nid, val, (uint32_t)(val & 0xFFFFu), SS_N3A_DELTA_COMMIT);
                        }
                        ss_commit();
                        ss_settle();
                    }
                    double dt = now_ns() - t0;
                    if (dt < best_batch_ns) {
                        best_batch_ns = dt;
                    }
                }
                double per_dirty = best_batch_ns / (double)(commits_per_sample * dirty_k);
                samples[s] = per_dirty;
                total_ns += best_batch_ns;
                total_dirty_ops += (uint64_t)(commits_per_sample * dirty_k);
            }

            qsort(samples, (size_t)bench_samples, sizeof(double), cmp_double);
            rp->p50_ns_per_dirty = percentile_sorted(samples, (size_t)bench_samples, 0.50);
            rp->p95_ns_per_dirty = percentile_sorted(samples, (size_t)bench_samples, 0.95);
            rp->mean_ns_per_dirty = total_ns / (double)total_dirty_ops;
            free(samples);
        }

        free(arena);
    }

    if (!parity_only) {
        double pmin = sum->ramp[0].p50_ns_per_dirty;
        double pmax = sum->ramp[0].p50_ns_per_dirty;
        double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
        for (size_t i = 0; i < 4u; i++) {
            double p = sum->ramp[i].p50_ns_per_dirty;
            if (p < pmin) pmin = p;
            if (p > pmax) pmax = p;
            double lx = ss_ln_d((double)sum->ramp[i].n_mounted);
            double ly = ss_ln_d(p > 1e-9 ? p : 1e-9);
            sx += lx;
            sy += ly;
            sxx += lx * lx;
            sxy += lx * ly;
        }
        sum->p50_ratio_max_min = (pmin > 0.0) ? (pmax / pmin) : 0.0;
        double denom = 4.0 * sxx - sx * sx;
        sum->p50_log_slope = (ss_abs_d(denom) > 1e-12) ? ((4.0 * sxy - sx * sy) / denom) : 0.0;

        printf("\n  Fixed-Boundary O(1) Scaling Across 1,000x Mounted UI Nodes (dirty_k = 4/commit):\n");
        for (size_t i = 0; i < 4u; i++) {
            const RampPoint *rp = &sum->ramp[i];
            printf("    N = %6" PRIu32 " | sleep = %7.3f%% | slab = %8" PRIu64 " B | p50 = %7.1f ns/dirty | p95 = %7.1f ns/dirty | mean = %7.1f ns/dirty\n",
                   rp->n_mounted, rp->sleep_ratio * 100.0, rp->arena_bytes,
                   rp->p50_ns_per_dirty, rp->p95_ns_per_dirty, rp->mean_ns_per_dirty);
        }
        printf("    max/min p50 ratio across 10^2..10^5 = %.3fx | log-log slope = %+.4f\n\n",
               sum->p50_ratio_max_min, sum->p50_log_slope);

        record_check(sum, ss_abs_d(sum->p50_log_slope) <= 0.15 && sum->p50_ratio_max_min <= 2.50,
                     "Flat O(1) per-dirty-node reconciliation across N in {100, 1000, 10000, 100000}",
                     parity_only);
    }
}

static int write_json_report(const char *path, const SuiteSummary *sum) {
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return -1;
    }
    fprintf(fp, "{\n");
    fprintf(fp, "  \"suite\": \"softshell-bench-fixed-boundary\",\n");
    fprintf(fp, "  \"passed\": %s,\n", (sum->failed_checks == 0u) ? "true" : "false");
    fprintf(fp, "  \"total_checks\": %" PRIu32 ",\n", sum->total_checks);
    fprintf(fp, "  \"failed_checks\": %" PRIu32 ",\n", sum->failed_checks);
    fprintf(fp, "  \"selftest_hash\": \"0x%08" PRIx32 "\",\n", sum->selftest_hash);
    fprintf(fp, "  \"selftest_slab_bytes\": %" PRIu64 ",\n", sum->selftest_slab_bytes);
    fprintf(fp, "  \"rewind_restore_abs_err\": %.1f,\n", sum->rewind_restore_abs_err);
    fprintf(fp, "  \"rewind_mid_memcmp\": %d,\n", sum->rewind_mid_memcmp);
    fprintf(fp, "  \"rewind_anchor_memcmp\": %d,\n", sum->rewind_anchor_memcmp);
    fprintf(fp, "  \"n5_leaked_slots\": %" PRIu64 ",\n", sum->n5_leaked_slots);
    fprintf(fp, "  \"n5_freelist_fragments\": %" PRIu64 ",\n", sum->n5_freelist_fragments);
    fprintf(fp, "  \"n5_outer_crosstalk\": %d,\n", sum->n5_outer_crosstalk);
    fprintf(fp, "  \"tamper_node16_refused\": \"%" PRIu32 "/128\",\n", sum->tamper_node128_detected);
    fprintf(fp, "  \"tamper_cell32_refused\": \"%" PRIu32 "/256\",\n", sum->tamper_cell256_detected);
    fprintf(fp, "  \"tamper_seal224_refused\": \"%" PRIu32 "/128\",\n", sum->tamper_seal128_detected);
    fprintf(fp, "  \"p50_ratio_max_min\": %.4f,\n", sum->p50_ratio_max_min);
    fprintf(fp, "  \"p50_log_slope\": %.6f,\n", sum->p50_log_slope);
    fprintf(fp, "  \"ramp\": [\n");
    for (size_t i = 0; i < 4u; i++) {
        const RampPoint *rp = &sum->ramp[i];
        fprintf(fp,
                "    {\"n_mounted\": %" PRIu32 ", \"dirty_per_commit\": %" PRIu32
                ", \"arena_bytes\": %" PRIu64 ", \"node_slab_bytes\": %" PRIu64
                ", \"cell_slab_bytes\": %" PRIu64 ", \"sleeping_nodes\": %" PRIu64
                ", \"sleep_ratio\": %.6f, \"quiescent_commits\": %" PRIu32
                ", \"state_digest\": \"0x%016" PRIx64 "\", \"p50_ns_per_dirty\": %.2f"
                ", \"p95_ns_per_dirty\": %.2f, \"mean_ns_per_dirty\": %.2f}%s\n",
                rp->n_mounted, rp->dirty_per_commit, rp->arena_bytes, rp->node_slab_bytes,
                rp->cell_slab_bytes, rp->sleeping_nodes, rp->sleep_ratio, rp->quiescent_commits,
                rp->state_digest, rp->p50_ns_per_dirty, rp->p95_ns_per_dirty,
                rp->mean_ns_per_dirty, (i + 1u < 4u) ? "," : "");
    }
    fprintf(fp, "  ]\n}\n");
    fclose(fp);
    return 0;
}

int main(int argc, char **argv) {
    int parity_only = 0;
    const char *json_out = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--parity") == 0 || strcmp(argv[i], "--deterministic") == 0) {
            parity_only = 1;
        } else if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) {
            json_out = argv[++i];
        }
    }

    SuiteSummary sum;
    memset(&sum, 0, sizeof(sum));

    if (!parity_only) {
        printf("softshell fixed-boundary verification & scaling benchmark\n");
    }

    run_primitives_and_selftest(&sum, parity_only);
    run_rewind_n5_and_tamper(&sum, parity_only);
    run_scaling_ramp(&sum, parity_only);

    printf("SUMMARY passed=%" PRIu32 "/%" PRIu32 " failed=%" PRIu32 " selftest_hash=0x%08" PRIx32 "\n",
           sum.total_checks - sum.failed_checks, sum.total_checks, sum.failed_checks, sum.selftest_hash);

    if (json_out) {
        if (write_json_report(json_out, &sum) != 0) {
            fprintf(stderr, "error: failed to write json report to %s\n", json_out);
            return 2;
        }
    }

    return (sum.failed_checks == 0u) ? 0 : 1;
}
