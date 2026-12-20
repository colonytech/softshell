/*
 * softshell_core.h — Fixed-Boundary-Cost Reactive UI Shell Core (ISO C11 / 0-Import WASM)
 *
 * Strict ISO C11, zero external dependencies, zero floating-point operations, zero hot-path heap.
 *   native:  cc -O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off
 *   wasm32:  clang --target=wasm32 -O3 -msimd128 -mbulk-memory -fno-builtin -nostdlib
 *            -ffp-contract=off -Wall -Wextra -Werror -Wl,--no-entry -Wl,--export-dynamic
 *            -Wl,--gc-sections
 *
 * Architecture:
 *   - Fixed Pass H reactive node slab: 16 B SoftshellNode16 + 32 B SoftshellCell32
 *     Every uint32 lane is an IEEE-754 float in [1.0, 2.0) (0x3F800000 | mantissa23)
 *     carrying 17-bit CRC-17 algebraic parity (0x1685B) and {1,1,1,1} XOR vacuum involution.
 *   - Inline 2-bit N3a wake trit in SoftshellNode16 (0 B extra memory):
 *       0 = SLEEP          (untouched subtree: 0 reads, 0 mutations, 0 optical writes)
 *       1 = PHASE_TRACK    (register-level deterministic phase advance)
 *       2 = DELTA_COMMIT   (O(1) dirty state/prop/layout reconciliation)
 *       3 = DISCONTINUITY  (structural mount/unmount or aperture jump)
 *   - Skilling 3D Hilbert + Fibonacci Zeckendorf spatial/tree addressing.
 *   - O(dirty) wake queue: sleeping nodes are never scanned during commit.
 *   - Exact N2 involutory XOR rewind (memcmp == 0, restore_abs_err == 0.0).
 *   - Isolated N5 speculative UI branches over a coalescing IMP-5 free-list (0 leaked slots,
 *     0 outer cross-talk, freelist_fragments == 1 after full rollback/commit).
 *   - 224 B IMP-9 incremental vault seal (64 B four-carrier Pass H header + 160 B HWM1-ORACLE
 *     frame binding position-bound 128-bit additive SipHash-2-4-128 sums, 16-shard Merkle-SHA256,
 *     SL(2, F_65521) reversible step tag, and delayed-key SHA-256 chain).
 *   - Section-4 conservation counters (every ledger column reported independently).
 */
#ifndef SOFTSHELL_CORE_H
#define SOFTSHELL_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__wasm__)
#define SS_API __attribute__((visibility("default")))
#else
#define SS_API
#endif

/* ── Carrier & Protocol Constants ─────────────────────────────────────────────────────────────── */

#define SS_VACUUM_WORD        UINT32_C(0x3F800000) /* IEEE-754 +1.0f normal-shell base            */
#define SS_MANT_MASK          UINT32_C(0x007FFFFF) /* 23-bit mantissa mask per lane               */
#define SS_CRC17_POLY         UINT32_C(0x1685B)    /* x^17+x^16+x^14+x^13+x^11+x^6+x^4+x^3+x+1    */

#define SS_MAX_NODES_LIMIT    UINT32_C(262143)     /* 18-bit parent_plus1 addressing limit        */
#define SS_NO_PARENT          UINT32_C(0xFFFFFFFF)
#define SS_N5_MAX_BRANCHES    16u

/* Inline 2-bit N3a wake trit in SoftshellNode16 (lane[3] bits [5:4]) */
#define SS_N3A_SLEEP          0u /* quiescent: 0 reads, 0 hook evals, 0 DOM/optical writes        */
#define SS_N3A_PHASE_TRACK    1u /* smooth deterministic phase advance in register                */
#define SS_N3A_DELTA_COMMIT   2u /* O(1) dirty state/prop/layout commit                           */
#define SS_N3A_DISCONTINUITY  3u /* structural mount/unmount, topology break, or aperture reset   */

/* Node kinds (5-bit field in SoftshellNode16 lane[0] bits [22:18]) */
#define SS_KIND_VACUUM        0u
#define SS_KIND_ELEMENT       1u
#define SS_KIND_TEXT          2u
#define SS_KIND_COMPONENT     3u
#define SS_KIND_FRAGMENT      4u
#define SS_KIND_SOFTSPACE     5u
#define SS_KIND_LIQUIDLIGHT   6u
#define SS_KIND_PORTAL        7u

/* Node flags (7-bit field in SoftshellNode16 lane[2] bits [22:16]) */
#define SS_FLAG_MOUNTED       0x01u
#define SS_FLAG_APERTURE      0x02u /* node carries a live liquidlight optical aperture            */
#define SS_FLAG_SOFTSPACE     0x04u /* node is bound to a softspace/softerspace port               */
#define SS_FLAG_SUBTREE_HINT  0x08u
#define SS_FLAG_EFFECT        0x10u
#define SS_FLAG_N5_PROMOTED   0x20u
#define SS_FLAG_STATIC_LOCK   0x40u /* hint: static surface expected to sleep at N3a = 0           */

/* Cell regimes (2-bit field in SoftshellCell32 lane[7] bits [5:4]) */
#define SS_CELL_VACUUM        0u
#define SS_CELL_STATE         1u /* scalar 64-bit reactive state / hook payload                   */
#define SS_CELL_APERTURE      2u /* 2D device-pixel optical aperture rect + state                 */
#define SS_CELL_PORT          3u /* bound softspace/softerspace cavity port                       */

/* Frame header flags */
#define SS_FRAME_MAGIC        UINT32_C(0x30465353) /* "SSF0"                                      */
#define SS_FRAME_STEP_EXACT   0x01u
#define SS_FRAME_ANCHOR       0x02u
#define SS_FRAME_REWOUND      0x04u

/* Oracle magic */
#define SS_ORACLE_MAGIC          UINT32_C(0x4F4D5748) /* "HWMO"                                   */

/* Merkle-focus, anti-bitdrift UI header seal, and sensitive-UI guard constants */
#define SS_FOCUS_MAX_SLOTS       64u
#define SS_SENSITIVE_MAX_OWNERS  64u
#define SS_HEADER_SEAL_MAGIC     UINT32_C(0x53485353) /* "SSHS"                                   */
#define SS_HDR_SEAL_ACTIVE       0x01u
#define SS_SENSITIVE_GUARD_MAGIC UINT32_C(0x47535353) /* "SSSG"                                   */

/* ── Binary Pass H & IMP-9 Structures ─────────────────────────────────────────────────────────── */

/*
 * SoftshellNode16 (16 B): one Pass H reactive fiber/node record.
 *   lane[0]: [17:0] parent_plus1 (0 = root/none) | [22:18] kind (5b)
 *   lane[1]: [15:0] prop_hash (16b)              | [22:16] depth (7b)
 *   lane[2]: [15:0] state_hash (16b)             | [22:16] flags (7b)
 *   lane[3]: [3:0]  epoch_tag (4b, 1..15 live)   | [5:4]   n3a (2b) | [22:6] crc17 (17b)
 */
typedef struct {
    uint32_t lane[4];
} SoftshellNode16;

/*
 * SoftshellCell32 (32 B): paired Pass H state/layout/phase/port cell.
 *   lane[0]: [22:0]  state_val[22:0]
 *   lane[1]: [22:0]  state_val[45:23]
 *   lane[2]: [17:0]  state_val[63:46] | [22:18] port_id[4:0]
 *   lane[3]: [13:0]  x (14b)          | [22:14] y[8:0] (9b)
 *   lane[4]: [4:0]   y[13:9] (5b)     | [18:5]  w (14b) | [22:19] h[3:0] (4b)
 *   lane[5]: [9:0]   h[13:4] (10b)    | [19:10] z_layer (10b) | [22:20] port_id[7:5] (3b)
 *   lane[6]: [15:0]  phase (16b)      | [22:16] delta_phase (7b signed two's complement, -64..63)
 *   lane[7]: [3:0]   epoch_lo (4b)    | [5:4]   regime (2b)   | [22:6] crc17 (17b)
 */
typedef struct {
    uint32_t lane[8];
} SoftshellCell32;

/* SoftshellFrameHeader (128 B, little-endian): one per committed epoch. */
typedef struct {
    uint32_t magic;            /*   0  "SSF0" = 0x30465353                                    */
    uint16_t version;          /*   4  0                                                      */
    uint16_t header_bytes;     /*   6  128                                                    */
    uint32_t max_nodes;        /*   8  fixed slab capacity                                    */
    uint32_t mounted_nodes;    /*  12  live mounted node count                                */
    uint32_t committed_dirty;  /*  16  nodes reconciled in this commit                        */
    uint32_t settled_count;    /*  20  nodes settled back to SLEEP in this commit             */
    int64_t  epoch;            /*  24  reversible signed commit clock                         */
    uint64_t tick;             /*  32  monotonic forward commit counter                       */
    uint32_t n3a_count[4];     /*  40  mounted node distribution across N3a 0..3              */
    uint32_t phase_tracked;    /*  56  active N3a=1 PHASE_TRACK nodes                         */
    uint32_t n2_depth;         /*  60  step-exact frames currently in N2 ring                 */
    uint32_t n5_active;        /*  64  active isolated N5 speculative branches                */
    uint32_t flags;            /*  68  SS_FRAME_*                                             */
    uint64_t sum_nodes[2];     /*  72  128-bit additive SipHash sum of node slab              */
    uint64_t sum_cells[2];     /*  88  128-bit additive SipHash sum of cell slab              */
    uint64_t sealed_bytes;     /* 104  total sealed carrier bytes (max_nodes * 48)            */
    uint64_t n5_slots_in_use;  /* 112  live N5 speculative delta slots                        */
    uint64_t chain;            /* 120  running SipHash chain across all committed headers     */
} SoftshellFrameHeader;

/* IMP-9 160 B HWM1-ORACLE frame (layout-compatible with softspace / liquidlight). */
typedef struct {
    uint32_t magic;                /*   0  "HWMO" = 0x4F4D5748                                */
    uint32_t flags;                /*   4  SL(2, F_65521) step state: q | (p << 16)           */
    uint64_t epoch;                /*   8  commit epoch                                       */
    uint8_t  dk_chain[32];         /*  16  delayed-key SHA-256 chain                          */
    uint8_t  prev_hash[32];        /*  48  SHA-256 of previous 160 B oracle frame             */
    uint8_t  world_root[32];       /*  80  SHA-256 binding shape & both 128-bit additive sums */
    uint8_t  payload_merkle16[32]; /* 112  16-shard Merkle-SHA256 over header64 || frame128   */
    uint8_t  siphash128[16];       /* 144  SipHash-2-4-128 MAC over bytes [0..143]            */
} SoftshellOracle160;

/* IMP-9 224 B incremental vault seal envelope. */
typedef struct {
    uint32_t header[16];           /*  64 B: four 16 B Pass H normal-shell carriers           */
    SoftshellOracle160 frame;      /* 160 B: HWM1-ORACLE frame                                */
} SoftshellSeal224;

/* Bounded compiled-focus handle (32 B, zero dynamic allocation). */
typedef struct {
    uint32_t root_node_id;         /*   0  subtree root node id                               */
    uint32_t active;               /*   4  1 when compiled & bound, 0 when empty              */
    uint64_t expected_digest;      /*   8  pinned 64-bit domain-merkle subtree digest         */
    uint64_t policy_digest;        /*  16  pinned header/policy digest (0 = unbound)          */
    uint64_t compiled_epoch;       /*  24  commit epoch when handle was compiled              */
} SoftshellFocusHandle;

/* SHA-bit anti-bitdrift UI header seal resident in bounded slab (160 B, zero padding). */
typedef struct {
    uint32_t magic;                      /*   0  "SSHS" = 0x53485353                          */
    uint32_t flags;                      /*   4  bit 0 = SS_HDR_SEAL_ACTIVE                   */
    uint64_t sealed_epoch;               /*   8  commit epoch when header was pinned          */
    uint8_t  rule_lock_sha256[32];       /*  16  immutable rule-lock SHA-256                  */
    uint8_t  original_intent_sha256[32]; /*  48  immutable original-intent SHA-256            */
    uint8_t  continuity_sha256[32];      /*  80  pinned continuity SHA-256                    */
    uint8_t  seal_sha256[32];            /* 112  SHA-256 binding digests, metadata, and key   */
    uint32_t pass_h_carrier[4];          /* 144  16 B Pass H normal-shell CRC-17 carrier      */
} SoftshellHeaderSeal;

/* Bounded <=64-owner sensitive-UI capture interlock guard in resident slab (48 B, zero padding). */
typedef struct {
    uint64_t owner_mask;           /*   0  64-bit owner occupancy mask (<= 64 owners)         */
    uint64_t generation;           /*   8  monotonic capture-interlock generation             */
    uint32_t active_count;         /*  16  popcount(owner_mask) in [0..64]                    */
    uint32_t magic;                /*  20  "SSSG" = 0x47535353                                */
    uint64_t tag_hi;               /*  24  upper 64 bits of SipHash-2-4-128 integrity MAC     */
    uint32_t pass_h_carrier[4];    /*  32  16 B Pass H normal-shell CRC-17 carrier (tag_lo)   */
} SoftshellSensitiveGuard;

/* ── Configuration, Views, Ledgers, and Selftest Report ───────────────────────────────────────── */

typedef struct {
    uint32_t max_nodes;      /* 0 -> 4096; range [16, 262143]                                 */
    uint32_t n2_frame_cap;   /* 0 -> 1024 step-exact frames                                   */
    uint32_t n2_delta_cap;   /* 0 -> auto (max(8192, max_nodes * 2))                          */
    uint32_t n5_slot_cap;    /* 0 -> auto (max(1024, min(16384, max_nodes)))                  */
    uint32_t flags;          /* reserved (0)                                                  */
    uint32_t reserved;
    uint64_t seal_key[2];    /* 128-bit IMP-9 seal key (0 -> deterministic canonical key)     */
} SsConfig;

typedef struct {
    uint32_t node_id;
    uint32_t parent_id;      /* SS_NO_PARENT when root/none                                   */
    uint32_t kind;
    uint32_t prop_hash;
    uint32_t state_hash;
    uint32_t depth;
    uint32_t flags;
    uint32_t n3a;
    uint32_t epoch_tag;
    uint32_t valid;          /* 1 when normal-shell & CRC-17 pass, 0 on tamper                */
} SsNodeView;

typedef struct {
    uint64_t state_val;
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
    uint32_t z_layer;
    uint32_t port_id;
    uint32_t phase;
    int32_t  delta_phase;
    uint32_t regime;
    uint32_t epoch_lo;
    uint32_t valid;          /* 1 when normal-shell & CRC-17 pass, 0 on tamper                */
    uint32_t pad;
} SsCellView;

/* Section-4 Conservation Ledgers: every column stays separate and is never summed into another. */
typedef struct {
    /* Ledger 1: logical UI tree */
    uint64_t max_nodes;
    uint64_t mounted_nodes;
    uint64_t peak_mounted_nodes;
    uint64_t total_mounts;
    uint64_t total_unmounts;
    /* Ledger 2: physical resident slab bytes (fixed boundary cut) */
    uint64_t bytes_nodes;
    uint64_t bytes_cells;
    uint64_t bytes_wake;
    uint64_t bytes_n2_ring;
    uint64_t bytes_n5_pool;
    uint64_t bytes_arena;
    uint64_t heap_alloc_hot_path;    /* invariant: always 0                                   */
    uint64_t external_disk_bytes;    /* invariant: always 0                                   */
    /* Ledger 3: O(dirty) wake reconciliation & N3a telemetry */
    int64_t  epoch;
    uint64_t last_dirty_count;
    uint64_t last_settled_count;
    uint64_t last_phase_tracks;
    uint64_t last_sleeping_nodes;
    uint64_t n3a_counts[4];
    uint64_t transitions[4][4];
    uint64_t total_commits;
    uint64_t total_dirty_nodes;
    uint64_t sleeping_nodes_skipped;
    /* Ledger 4: N2 rewind, N5 speculative branches & IMP-9 integrity */
    uint64_t n2_frames_stored;
    uint64_t n2_deltas_stored;
    uint64_t n2_rewinds;
    uint64_t n2_frames_rewound;
    uint64_t n5_branches_active;
    uint64_t n5_slots_in_use;
    uint64_t n5_slots_peak;
    uint64_t n5_freelist_fragments;
    uint64_t n5_leaked_slots;
    uint64_t n5_commits;
    uint64_t n5_rollbacks;
    uint64_t seal_commits;
    uint64_t parity_failures;
    /* Ledger 5 (appended): merkle-focus, anti-bitdrift header seal & sensitive-ui guard */
    uint64_t focus_hits;
    uint64_t focus_misses;
    uint64_t focus_subtrees_skipped;
    uint64_t header_sealed;
    uint64_t header_verifies;
    uint64_t header_drift_refusals;
    uint64_t sensitive_guard_active_owners;
    uint64_t sensitive_guard_acquires;
    uint64_t sensitive_guard_releases;
    uint64_t sensitive_guard_generation;
} SsStats;

typedef struct {
    uint32_t passed;
    uint32_t n_nodes;
    uint32_t hilbert_errors;
    uint32_t zeckendorf_errors;
    uint32_t parity_errors;
    uint32_t vacuum_inv_errors;
    uint32_t wake_errors;
    uint32_t rewind_errors;
    uint32_t n5_errors;
    uint32_t n5_leaked_slots;
    uint32_t n5_freelist_fragments;
    uint32_t tamper_node_detected;
    uint32_t tamper_node_tested;
    uint32_t tamper_cell_detected;
    uint32_t tamper_cell_tested;
    uint32_t tamper_seal_detected;
    uint32_t tamper_seal_tested;
    uint32_t selftest_hash;
    uint32_t sleep_permille;
    uint32_t pad;
    uint64_t resident_slab_bytes;
    uint32_t focus_errors;
    uint32_t header_seal_errors;
    uint32_t sensitive_guard_errors;
    uint32_t tamper_header_detected;
    uint32_t tamper_header_tested;
    uint32_t tamper_guard_detected;
    uint32_t tamper_guard_tested;
    uint32_t pad2;
} SsSelftestReport;

/* ── Lifecycle & Arena ────────────────────────────────────────────────────────────────────────── */

SS_API uint64_t ss_arena_bytes(const SsConfig *cfg);
SS_API int32_t  ss_init(void *arena, uint64_t arena_bytes, const SsConfig *cfg);
SS_API const SsStats *ss_stats(void);
SS_API const SoftshellFrameHeader *ss_frame_header(void);
SS_API const SoftshellSeal224 *ss_seal_envelope(void);

/* ── O(1) Reactive Node & Cell Operations ─────────────────────────────────────────────────────── */

SS_API int32_t  ss_mount_node(uint32_t parent_id, uint32_t kind, uint32_t prop_hash,
                              uint32_t state_hash, uint64_t state_val, uint32_t flags);
SS_API int32_t  ss_unmount_node(uint32_t node_id);
SS_API int32_t  ss_set_state(uint32_t node_id, uint64_t state_val, uint32_t state_hash,
                             uint32_t n3a_mode);
SS_API int32_t  ss_set_props(uint32_t node_id, uint32_t prop_hash, uint32_t flags);
SS_API int32_t  ss_set_layout(uint32_t node_id, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              uint32_t z_layer, uint32_t port_id, uint32_t cell_regime);
SS_API int32_t  ss_set_phase_track(uint32_t node_id, uint32_t phase, int32_t delta_phase);
SS_API int32_t  ss_mark_dirty(uint32_t node_id, uint32_t n3a_mode);

/* ── O(dirty) Wake Commit & Fail-Closed Reads ─────────────────────────────────────────────────── */

SS_API uint32_t ss_commit(void);
SS_API uint32_t ss_settle(void);
SS_API uint32_t ss_committed_count(void);
SS_API const uint32_t *ss_committed_list(void);
SS_API const uint8_t  *ss_committed_n3a(void);
SS_API int32_t  ss_read_node(uint32_t node_id, SsNodeView *out);
SS_API int32_t  ss_read_cell(uint32_t node_id, SsCellView *out);
SS_API uint64_t ss_node_hilbert_key(uint32_t node_id);

/* ── N2 Involutory XOR Rewind ─────────────────────────────────────────────────────────────────── */

SS_API int32_t  ss_anchor(void);
SS_API int32_t  ss_rewind(uint32_t steps);
SS_API int32_t  ss_rewind_to_anchor(void);

/* ── N5 Speculative Isolated UI Branches (IMP-5 Coalescing Pool) ──────────────────────────────── */

SS_API int32_t  ss_n5_begin(void);
SS_API int32_t  ss_n5_set_state(int32_t branch_id, uint32_t node_id, uint64_t state_val,
                                uint32_t state_hash, uint32_t n3a_mode);
SS_API int32_t  ss_n5_set_layout(int32_t branch_id, uint32_t node_id, uint32_t x, uint32_t y,
                                 uint32_t w, uint32_t h, uint32_t z_layer, uint32_t port_id,
                                 uint32_t cell_regime);
SS_API int32_t  ss_n5_read_node(int32_t branch_id, uint32_t node_id, SsNodeView *out);
SS_API int32_t  ss_n5_read_cell(int32_t branch_id, uint32_t node_id, SsCellView *out);
SS_API uint32_t ss_n5_dirty_count(int32_t branch_id);
SS_API int32_t  ss_n5_commit(int32_t branch_id);
SS_API int32_t  ss_n5_rollback(int32_t branch_id);

/* ── IMP-9 Vault Integrity & Raw Slab Access (Verification / Tamper Audits) ───────────────────── */

SS_API int32_t  ss_seal_verify_envelope(void);
SS_API int32_t  ss_seal_audit(void);
SS_API uint32_t ss_parity_scan(void);
SS_API uint32_t *ss_node_words(void);
SS_API uint32_t *ss_cell_words(void);
SS_API uint32_t *ss_seal_words(void);

/* ── Domain-Merkle + Compiled-Focus O(1) Subtree Invalidation ─────────────────────────────────── */

SS_API uint64_t ss_subtree_digest(uint32_t node_id);
SS_API int32_t  ss_focus_compile(uint32_t root_node_id, uint64_t policy_digest,
                                 SoftshellFocusHandle *out);
SS_API int32_t  ss_focus_verify(const SoftshellFocusHandle *handle);
SS_API int32_t  ss_focus_verify_subtree(uint32_t root_node_id, uint64_t expected_digest);
SS_API int32_t  ss_focus_bind_slot(uint32_t slot, uint32_t root_node_id, uint64_t policy_digest);
SS_API int32_t  ss_focus_verify_slot(uint32_t slot);
SS_API int32_t  ss_focus_evict_slot(uint32_t slot);
SS_API const SoftshellFocusHandle *ss_focus_slot_view(uint32_t slot);

/* ── SHA-Bit Anti-Bitdrift UI Header Seal (Fail-Closed) ───────────────────────────────────────── */

SS_API int32_t  softshell_header_seal(const uint8_t rule_lock_sha256[32],
                                      const uint8_t original_intent_sha256[32],
                                      const uint8_t continuity_sha256[32]);
SS_API int32_t  softshell_header_verify(const uint8_t rule_lock_sha256[32],
                                        const uint8_t original_intent_sha256[32],
                                        const uint8_t continuity_sha256[32]);
SS_API int32_t  ss_commit_with_header(const uint8_t rule_lock_sha256[32],
                                      const uint8_t original_intent_sha256[32],
                                      const uint8_t continuity_sha256[32]);
SS_API const SoftshellHeaderSeal *ss_header_seal_view(void);
SS_API uint32_t *ss_header_seal_words(void);

/* ── Bounded <=64-Owner Sensitive-UI Capture Interlock Guard ──────────────────────────────────── */

SS_API int32_t  softshell_sensitive_guard_acquire(uint32_t owner_id);
SS_API int32_t  softshell_sensitive_guard_release(uint32_t owner_id);
SS_API int32_t  softshell_sensitive_guard_active(void);
SS_API uint64_t softshell_sensitive_guard_mask(void);
SS_API uint32_t softshell_sensitive_guard_count(void);
SS_API uint64_t softshell_sensitive_guard_generation(void);
SS_API const SoftshellSensitiveGuard *ss_sensitive_guard_view(void);
SS_API uint32_t *ss_sensitive_guard_words(void);

/* ── Pure Primitives & Bit-Exact Selftest ─────────────────────────────────────────────────────── */

SS_API uint64_t ss_hilbert3_encode(uint32_t x, uint32_t y, uint32_t z, uint32_t bits);
SS_API void     ss_hilbert3_decode(uint64_t key, uint32_t bits, uint32_t *x, uint32_t *y, uint32_t *z);
SS_API void     ss_zeckendorf_encode(uint64_t n, uint64_t *lo, uint64_t *hi);
SS_API uint64_t ss_zeckendorf_decode(uint64_t lo, uint64_t hi);
SS_API uint32_t ss_crc17(const uint32_t *lanes, uint32_t n_lanes);
SS_API int32_t  ss_node16_check(const uint32_t *lanes);
SS_API int32_t  ss_cell32_check(const uint32_t *lanes);
SS_API int32_t  ss_vacuum_involution_check(const uint32_t *lanes, uint32_t n_lanes);
SS_API void     ss_siphash24_128(const uint8_t key[16], const uint8_t *msg, uint32_t len, uint8_t out[16]);
SS_API void     ss_sha256(const uint8_t *msg, uint32_t len, uint8_t out[32]);
SS_API void     ss_merkle16_sha256(const uint8_t *msg, uint32_t len, uint8_t out[32]);
SS_API int32_t  ss_selftest(void *arena, uint64_t arena_bytes, uint32_t n_nodes, uint64_t seed,
                            SsSelftestReport *out);

#ifdef __cplusplus
}
#endif

#endif /* SOFTSHELL_CORE_H */
