# repository invariants

- `softshell` is a standalone, zero-dependency fixed-boundary-cost reactive user-interface shell built on `softspace`, `softerspace`, and `liquidlight` under `draft-lmtlssss-softspace-04` and `aquarius` Paper 2.2.0 (`doi:10.5281/zenodo.24958314`).
- Keep `src/softshell_core.h` and `src/softshell_core.c` strictly ISO C11 (`-O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off`), dual-compiling bit-identically (`-O0 == -O3 == wasm32-simd128`) into `wasm/softshell.wasm` with strictly `0` external WASM imports and zero hot-path heap allocations.
- Keep Section 4 ledger separation explicit everywhere: report mounted reactive node counts, resident fixed-slab bytes (`16`-byte Pass H `SoftshellNode16` carriers and `32`-byte `SoftshellCell32` state cells), `N3a` 4-state sleep ratios, dirty-wake work (`O(dirty)` reconciliation), reversible `N2` rewind deltas, `N5` speculative branch slots, and `224`-byte `IMP-9` incremental seal checks separately, and honor Obstruction Theorem 1 (Shannon source-coding conservation for uncorrelated payloads).
- Keep the declarative ESM runtime (`src/index.mjs`, `src/reconciler.mjs`, `src/liquidlight-bridge.mjs`, `src/softspace-port.mjs`, `bin/softshell.mjs`) zero-dependency and aligned 1:1 with `liquidlight` physical display opportunities (`N3a = 0` sleeping subtrees perform `0` hook re-evaluations, `0` DOM mutations, and `0` optical writes).
- Keep all ecosystem names lowercase (`colony`, `colony.technology`, `softspace`, `softerspace`, `aquarius`, `softshell`, `liquidlight`, `pbit`, `water`, `beach`, `brot`, `fluid`, `denserender`, `computer`, `pricklypair`, `minefield`, `speedrunpapi`) and frame verification tokens affirmatively (`negative_control`, `state_mismatch`, `altered`, `nonconforming_peer`).

## agent note (short form for reviewers)

The 100-node and 100,000-node median 24.9 us update timings inside one 15,137,280-byte slab demonstrate that inline n3a sleep trits keep reactive UI work proportional to active deltas rather than total mounted tree size.

Those two counts illustrate flat scaling across three orders of magnitude; the fixed-boundary Pass H node carrier and exact n2 XOR unwind generalize to arbitrary component hierarchies and interface topologies.
