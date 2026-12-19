<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/mark-dark.svg">
  <source media="(prefers-color-scheme: light)" srcset="assets/mark.svg">
  <img alt="softshell" src="assets/mark.svg" width="112">
</picture>

# softshell

**Fixed-boundary-cost reactive user-interface shell in strict ISO C11, `60,964 B` zero-import `wasm32-simd128`, and zero-dependency ESM.**

`softshell` replaces full-tree virtual-DOM diffing with one statically bounded slab of `16`-byte Pass H reactive node carriers (`SoftshellNode16`), paired `32`-byte state and layout cells (`SoftshellCell32`), inline 2-bit `N3a` wake trits, reversible `N2` XOR state history, isolated `N5` speculative branches, and a `224`-byte `IMP-9` incremental vault seal. Unchanged subtrees stay in `N3a = 0` (`SLEEP`) and perform `0` hook re-evaluations, `0` DOM mutations, and `0` optical writes while active components reconcile in $O(\text{dirty})$ time independent of total mounted tree size.

The folded taco-shell mark is derived from an analytic boundary-cut shell membrane whose parametric equations and drafting coordinates are recorded in [`docs/PRIMITIVE.md`](docs/PRIMITIVE.md).

## Quickstart

### Run Immediately With `npx` (Zero Compilation, Zero Dependencies)

```sh
npx --yes github:colonytech/softshell verify
npx --yes github:colonytech/softshell bench --dirty 4 --frames 200
npx --yes github:colonytech/softshell demo
npx --yes github:colonytech/softshell init my-shell-app
```

### Install Locally With `curl | sh` (macOS + Linux)

```sh
curl -fsSL https://raw.githubusercontent.com/colonytech/softshell/main/install.sh | sh
softshell verify
softshell bench --dirty 4 --frames 200
```

### Build and Verify From Source

```sh
git clone https://github.com/colonytech/softshell.git
cd softshell
make test
make bench
```

## Declarative ESM Usage

`softshell` exposes a familiar component and hook interface (`h`, `Fragment`, `mount`, `renderToString`, `useState`, `useMemo`, `useEffect`, `useRef`, `useSoftspace`, `useLiquidLight`, `useRewind`, `useN5Branch`) backed directly by `wasm/softshell.wasm`:

```js
import {
  h,
  mount,
  useState,
  useRewind,
  useN5Branch,
  useSoftspace,
  useLiquidLight,
  createSoftspacePort,
  createLiquidLightBridge,
} from '@colonytech/softshell';

const pbitPort = createSoftspacePort({ program: 'pbit' });
const bridge = createLiquidLightBridge();

function StaticTitle() {
  // Stays in N3a = 0 (SLEEP): 0 re-renders and 0 DOM mutations across sibling updates.
  return h('header', null, h('h1', null, 'softshell'));
}

function Inspector() {
  const [count, setCount] = useState(0);
  const history = useRewind();
  const n5 = useN5Branch();
  const cavity = useSoftspace(pbitPort, (s) => `${s.program}@${s.tick}`);
  const aperture = useLiquidLight(bridge, { x: 0, y: 0, w: 320, h: 180, zLayer: 1 });

  return h('section', { 'data-aperture': aperture.apertureId },
    h('p', null, `count=${count} cavity=${cavity} epoch=${history.epoch}`),
    h('button', { onClick: () => setCount((c) => c + 1) }, '+1'),
    h('button', { onClick: () => pbitPort.step(1n) }, 'step pbit'),
    h('button', { onClick: () => history.rewind(1) }, 'rewind'),
    h('button', {
      onClick: () => {
        const branch = n5.begin();
        n5.preview(branch, () => setCount((c) => c + 100));
        n5.rollback(branch);
      },
    }, 'speculate and rollback')
  );
}

const app = await mount(h('main', null, h(StaticTitle, null), h(Inspector, null)));
console.log(app.toString());
```

## Section 4 Fixed-Boundary Conservation Ledger

`softshell` keeps every physical ledger column separate under `draft-lmtlssss-softspace-04` and Obstruction Theorem 1:

- **Ledger 1, Logical Mounted Tree (`max_nodes` up to `262,143` per arena):** Each mounted component, element, text node, `softspace` port, or `liquidlight` aperture occupies one `16`-byte `SoftshellNode16` fiber record and one `32`-byte `SoftshellCell32` state/layout record addressed over a bijective Skilling 3D Hilbert and Fibonacci Zeckendorf hierarchy.
- **Ledger 2, Physical Resident Slab Bytes (Fixed Boundary Cut):** One static arena holds the Pass H normal-shell `[1.0, 2.0)` node slab (`16 B x max_nodes`), cell slab (`32 B x max_nodes`), dirty wake queue, bounded `N2` delta ring, and coalescing `N5` speculative pool. Hot-path heap allocations equal `0` (`heap_alloc_hot_path = 0`) and external disk writes equal `0 B` (`external_disk_bytes = 0`).
- **Ledger 3, Zero-Byte `N3a` 4-State Wake Reconciliation ($O(\text{dirty})$):** Two inline bits inside `SoftshellNode16` encode `0 = SLEEP`, `1 = PHASE_TRACK`, `2 = DELTA_COMMIT`, and `3 = DISCONTINUITY`. Sleeping nodes are never scanned during commit. In `src/liquidlight-bridge.mjs`, calm UI chrome triggers `0` optical invalidations and `0` display requests, while woken optical apertures coalesce to strictly `1` display opportunity per physical refresh cadence.
- **Ledger 4, Reversible `N2` History, `N5` Speculative Branches, `IMP-9` Seal, and Shannon Conservation:** Every commit records self-inverse `N2` XOR deltas and updates a `224`-byte `IMP-9` incremental seal (`64 B` Pass H header plus `160 B` `HWM1-ORACLE` frame binding 128-bit additive SipHash-2-4-128 sums, 16-shard Merkle-SHA256, and a delayed-key SHA-256 chain). Smooth phase tracks (`N3a = 1`) advance in registers without allocating delta bytes; uncorrelated arbitrary state payloads consume literal bytes inside their fixed `32`-byte cells and `N2` delta ring in accordance with Shannon source-coding conservation.

## Verified Parity and Apple M6 Measurements

Measured on one Apple M6 (`Mac18,5`, macOS `27.0`, Apple clang `21.0.0`, Homebrew LLVM `23.1.7`, Node `v26.15.0`):

- **Bit-Exact Triple Parity (`-O0 == -O3 == wasm32-simd128`):** `wasm/softshell.wasm` (`60,964 B`, `0` external imports, `52` exports) matches native C11 `-O0` and `-O3` bit-for-bit (`selftest_hash = 0x1d9248d9` at `N = 256`, `selftest_hash = 0x7797796c` at `N = 1,024`, `0` byte differences between `-O0` and `-O3` verification transcripts).
- **Fail-Closed Carrier and Vault Integrity (`negative_control` / `altered`):** `128/128` single-bit flips in `SoftshellNode16`, `256/256` single-bit flips in `SoftshellCell32`, and `1792/1792` single-bit flips across `SoftshellSeal224` are rejected by 17-bit CRC-17 (`0x1685B`) algebraic parity and `IMP-9` verification. `{1,1,1,1}` single-XOR vacuum involution holds with `0` errors.
- **Exact `N2` Rewind and Zero-Leak `N5` Speculation:** Midpoint and anchor `N2` rewinds restore node and cell slabs bit-for-bit (`memcmp == 0`, `restore_abs_err = 0.0`). Concurrent `N5` speculative branches preview and roll back with `0` outer cross-talk, `0` leaked slots, and `1` coalesced free-list span.

### Fixed-Boundary $O(1)$ Scaling Across $10^2 \to 10^5$ Mounted Nodes (`4` Dirty Nodes / Frame, `200` Frames)

| Mounted Nodes (`N`) | `N3a = 0` Sleep | Node + Cell Carriers | Total Arena Slab | Native C11 `-O3` (`us/frame`) | Freestanding WASM (`us/frame`) | Sealed Chain Digest (Native == WASM) |
|---:|---:|---:|---:|---:|---:|---|
| `100` | `96.000%` | `4,800 B` | `1,224,464 B` | `8.48` | `14.58` | `0x3d78feda237e0579` |
| `1,000` | `99.600%` | `48,000 B` | `1,338,752 B` | `8.47` | `11.30` | `0x7d02c777a915f4fa` |
| `10,000` | `99.960%` | `480,000 B` | `2,481,728 B` | `8.41` | `10.81` | `0xe7de0e436411480f` |
| `100,000` | `99.996%` | `4,800,000 B` | `13,911,728 B` | `8.35` | `10.82` | `0xb3b597fa208b0ee9` |

Across a `1,000x` increase in mounted nodes (`100` to `100,000`), independent C11 `commit + settle` verification (`tests/bench_fixed_boundary.c`, `21/21` checks passed; `tests/verify_softshell.mjs`, `49/49` checks passed) measures `p50` per-dirty-node sealed latency of `3,953.1 / 3,960.9 / 3,960.9 / 3,820.3 ns` (`max/min` ratio `1.037x`, log-log slope `-0.0045`, `0` hot-path heap allocations, `0 B` external disk writes).

## Layout

| Path | Content |
|---|---|
| `assets/mark.svg`, `assets/mark-dark.svg` | Canonical `512x512` folded boundary-cut soft-tortilla SVG marks (light `#000000` and dark `#ffffff`) |
| `docs/PRIMITIVE.md` | Analytic Euler elastica soft fold, boundary cut, filling strata `N2/N3a/N4/N5`, and drafting dimensions |
| `src/softshell_core.h`, `src/softshell_core.c` | Freestanding ISO C11 Pass H reactive slab, `N3a` wake queue, `N2` rewind, `N5` branches, and `224 B` `IMP-9` seal |
| `wasm/softshell.wasm` | Zero-import `wasm32-simd128` core binary (`60,964 B`) |
| `src/index.mjs`, `src/reconciler.mjs` | Zero-dependency declarative ESM component and hook runtime |
| `src/liquidlight-bridge.mjs` | `1:1` `N3a` dirty-aperture wake bridge to the `liquidlight` display-observer driver |
| `src/softspace-port.mjs` | Uniform reactive port adapter for `softspace` and `softerspace` cavities (`pbit`, `water`, `beach`, `brot`, `fluid`, `denserender`, `computer`, `pricklypair`, `minefield`, `speedrunpapi`) |
| `bin/softshell.mjs` | Zero-dependency CLI (`verify`, `bench`, `demo`, `init`) |
| `examples/liquidlight-counter.mjs` | Runnable reactive counter, `liquidlight` aperture, `softspace` port, `N2` rewind, and `N5` branch demo |
| `tests/bench_fixed_boundary.c`, `tests/verify_softshell.mjs` | Independent C11 scaling benchmark and end-to-end ESM verification suite |

## Lineage

Part of the `colony.technology` and `aquarius` `softspace` stack (`draft-lmtlssss-softspace-04`, `aquarius` Paper 2.2.0 `doi:10.5281/zenodo.24958314`, and `liquidlight`).

## License

Apache-2.0 (`LICENSE`). Copyright (c) 2026 colony.technology.
