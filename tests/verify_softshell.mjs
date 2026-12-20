#!/usr/bin/env node
// tests/verify_softshell.mjs — Independent End-to-End Verification Suite for softshell
//
// Verifies:
//   1. 0-import freestanding wasm/softshell.wasm binary validation & ABI exports
//   2. Bit-exact -O0 == -O3 == wasm32-simd128 selftest_hash parity across seeds & sizes
//   3. Reactive h(), Fragment, renderToString, useState, useMemo, useEffect, useRef on virtual & DOM hosts
//   4. N3a = 0 sleeping subtrees perform 0 hook re-evaluations and 0 DOM mutations
//   5. Synchronized useRewind() bit-exact N2 time-scrubbing across WASM slab + hooks + host DOM
//   6. Isolated useN5Branch() speculative UI preview, rollback (0 leaked slots), and commit promotion
//   7. liquidlight-bridge.mjs 1:1 display-opportunity coalescing & softspace-port.mjs multi-cavity integration
//   8. CLI subcommands (verify, bench, demo, init) & fail-closed IMP-9 tamper refusal (negative_control)

import { execFileSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

import {
  CELL_REGIME,
  FOCUS_MAX_SLOTS,
  Fragment,
  N3A,
  NODE_FLAGS,
  NODE_KIND,
  SENSITIVE_MAX_OWNERS,
  SOFTSPACE_PROGRAMS,
  SoftshellWasmCore,
  createElement,
  createLiquidLightBridge,
  createReconciler,
  createShell,
  createSoftspacePort,
  createVirtualHost,
  h,
  loadSoftshellCore,
  mount,
  mountSync,
  renderToString,
  useCompiledFocus,
  useEffect,
  useHeaderSeal,
  useLiquidLight,
  useMemo,
  useN5Branch,
  useRef,
  useRewind,
  useSensitiveGuard,
  useSoftspace,
  useState,
} from '../src/index.mjs';
import { createDomHost } from '../src/reconciler.mjs';

const TESTS_DIR = dirname(fileURLToPath(import.meta.url));
const ROOT = resolve(TESTS_DIR, '..');
const WASM_FILE = join(ROOT, 'wasm', 'softshell.wasm');
const CORE_C = join(ROOT, 'src', 'softshell_core.c');
const CLI_MJS = join(ROOT, 'bin', 'softshell.mjs');
const NATIVE_BIN = join(ROOT, 'bin', 'softshell');

const outIdx = process.argv.indexOf('--out');
const OUT_PATH = outIdx > 0 && outIdx + 1 < process.argv.length ? process.argv[outIdx + 1] : null;

const checks = [];
let currentSection = 'init';

function check(name, ok, detail = '') {
  const passed = Boolean(ok);
  checks.push({ section: currentSection, name, ok: passed, detail: String(detail) });
  const tag = passed ? '  [ok]' : '  [FAIL]';
  const suffix = detail !== '' ? ` (${detail})` : '';
  console.log(`${tag} ${currentSection}: ${name}${suffix}`);
}

function equalUint32Arrays(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return false;
  }
  return true;
}

// ── 1. Freestanding 0-Import WASM Audit ─────────────────────────────────────────────────────────
currentSection = 'wasm-zero-import';
const wasmBytes = readFileSync(WASM_FILE);
check('wasm/softshell.wasm exists and non-empty', wasmBytes.byteLength > 1024, `${wasmBytes.byteLength} B`);
check('WebAssembly.validate(wasmBytes)', WebAssembly.validate(wasmBytes));

const compiledMod = new WebAssembly.Module(wasmBytes);
const wasmImports = WebAssembly.Module.imports(compiledMod);
const wasmExports = WebAssembly.Module.exports(compiledMod);
check('wasm/softshell.wasm has strictly 0 external imports', wasmImports.length === 0, `imports=${wasmImports.length}`);

const exportNames = new Set(wasmExports.map((e) => e.name));
const requiredSymbols = [
  'memory', '__heap_base', 'ss_arena_bytes', 'ss_init', 'ss_stats', 'ss_frame_header',
  'ss_seal_envelope', 'ss_mount_node', 'ss_unmount_node', 'ss_set_state', 'ss_set_props',
  'ss_set_layout', 'ss_set_phase_track', 'ss_commit', 'ss_settle', 'ss_anchor', 'ss_rewind',
  'ss_rewind_to_anchor', 'ss_n5_begin', 'ss_n5_set_state', 'ss_n5_commit', 'ss_n5_rollback',
  'ss_seal_verify_envelope', 'ss_seal_audit', 'ss_parity_scan', 'ss_selftest',
  'ss_subtree_digest', 'ss_focus_compile', 'ss_focus_verify', 'ss_focus_verify_subtree',
  'ss_focus_bind_slot', 'ss_focus_verify_slot', 'ss_focus_evict_slot',
  'softshell_header_seal', 'softshell_header_verify', 'ss_commit_with_header',
  'softshell_sensitive_guard_acquire', 'softshell_sensitive_guard_release',
  'softshell_sensitive_guard_active', 'softshell_sensitive_guard_mask',
  'softshell_sensitive_guard_count', 'softshell_sensitive_guard_generation',
];
const missingSymbols = requiredSymbols.filter((s) => !exportNames.has(s));
check('wasm exports complete C11 ABI surface', missingSymbols.length === 0, `exported=${exportNames.size}`);

// ── 2. Bit-Exact -O0 == -O3 == wasm32-simd128 Selftest Parity ──────────────────────────────────
currentSection = 'triple-parity';
const parityTmp = mkdtempSync(join(tmpdir(), 'softshell-parity-'));
let tripleParityHash = '';
try {
  const binO0 = join(parityTmp, 'softshell_o0');
  const binO3 = join(parityTmp, 'softshell_o3');
  const commonFlags = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-ffp-contract=off', '-DSOFTSHELL_NATIVE_MAIN', CORE_C];
  execFileSync('cc', ['-O0', ...commonFlags, '-o', binO0], { stdio: 'pipe' });
  execFileSync('cc', ['-O3', ...commonFlags, '-o', binO3], { stdio: 'pipe' });

  const wasmCore = await SoftshellWasmCore.instantiate(wasmBytes);
  for (const [nodes, seedHex, seedBig] of [
    [256, '0x50F75E11C0DE0001', 0x50F75E11C0DE0001n],
    [1024, '0x9E3779B97F4A7C15', 0x9E3779B97F4A7C15n],
  ]) {
    const o0 = JSON.parse(execFileSync(binO0, ['verify', '--nodes', String(nodes), '--seed', seedHex], { encoding: 'utf8' }));
    const o3 = JSON.parse(execFileSync(binO3, ['verify', '--nodes', String(nodes), '--seed', seedHex], { encoding: 'utf8' }));
    const wm = wasmCore.selftest(nodes, seedBig);

    if (nodes === 256) tripleParityHash = wm.selftest_hash;

    check(
      `-O0 == -O3 == WASM selftest_hash match (N=${nodes})`,
      o0.status === 'PASS' && o3.status === 'PASS' && wm.status === 'PASS' &&
        o0.selftest_hash === o3.selftest_hash && o3.selftest_hash === wm.selftest_hash,
      `hash=${wm.selftest_hash}`
    );
    check(
      `zero core invariant errors & exact slab bytes (N=${nodes})`,
      o0.hilbert_errors === 0 && o0.zeckendorf_errors === 0 && o0.parity_errors === 0 &&
        o0.vacuum_inv_errors === 0 && o0.wake_errors === 0 && o0.rewind_errors === 0 &&
        o0.n5_errors === 0 && o0.n5_leaked_slots === 0 &&
        o0.resident_slab_bytes === o3.resident_slab_bytes &&
        o3.resident_slab_bytes === wm.resident_slab_bytes,
      `slab=${wm.resident_slab_bytes} B`
    );
  }
} finally {
  rmSync(parityTmp, { recursive: true, force: true });
}

// ── 3. Reactive h(), Fragment, renderToString, useState, useMemo, useEffect, useRef ────────────
currentSection = 'declarative-vdom-hooks';
check('createElement aliases h', createElement === h);

function SsrBadge({ label, count }) {
  const doubled = useMemo(() => count * 2, [count]);
  return h(Fragment, null,
    h('span', { className: 'badge', 'data-count': count }, `${label}:${doubled}`),
    h('hr', { className: 'divider' })
  );
}
const ssrHtml = renderToString(h('section', { id: 'hero' }, h(SsrBadge, { label: 'items & <tags>', count: 7 })));
check(
  'renderToString serializes components, Fragments, void tags, and escapes HTML',
  ssrHtml === '<section id="hero"><span class="badge" data-count="7">items &amp; &lt;tags&gt;:14</span><hr class="divider"></section>'
);

let staticHeaderRenders = 0;
let staticSidebarRenders = 0;
let memoComputations = 0;
let effectRuns = 0;
let effectCleanups = 0;
let capturedRef = null;
let setCountExternal = null;
let setLabelExternal = null;

function StaticHeader({ title }) {
  staticHeaderRenders++;
  return h('header', { className: 'hdr' }, h('h1', null, title));
}

function StaticSidebar({ items }) {
  staticSidebarRenders++;
  return h('aside', { className: 'sidebar' },
    items.map((it, idx) => h('div', { key: idx, className: 'nav-item' }, it))
  );
}

function CounterPanel() {
  const [count, setCount] = useState(0);
  const [label, setLabel] = useState('alpha');
  const boxRef = useRef(null);
  setCountExternal = setCount;
  setLabelExternal = setLabel;

  const parityLabel = useMemo(() => {
    memoComputations++;
    return count % 2 === 0 ? 'even' : 'odd';
  }, [count]);

  useEffect(() => {
    effectRuns++;
    capturedRef = boxRef.current;
    return () => {
      effectCleanups++;
    };
  }, [count]);

  return h('section', { ref: boxRef, className: 'panel' },
    h('strong', { className: 'val' }, `${label}=${count}`),
    h('em', { className: 'memo' }, parityLabel)
  );
}

const sidebarItems = Array.from({ length: 64 }, (_, i) => `item-${i}`);
function AppShell() {
  return h('main', { className: 'shell' },
    h(StaticHeader, { title: 'softshell' }),
    h(CounterPanel, null),
    h(StaticSidebar, { items: sidebarItems })
  );
}

const vhost = createVirtualHost();
const app = await mount(h(AppShell, null), null, { host: vhost, maxNodes: 1024 });

check('initial mount renders full tree', app.toString().includes('<strong class="val">alpha=0</strong>'));
check('useRef binds host element on mount', capturedRef !== null && capturedRef.tagName === 'section');
check('useEffect runs once on initial mount', effectRuns === 1 && effectCleanups === 0);
check('useMemo computes once on initial mount', memoComputations === 1);

// Update label only: count did not change -> useMemo([count]) and useEffect([count]) must NOT re-run!
setLabelExternal('beta');
check('state update renders new label', app.toString().includes('<strong class="val">beta=0</strong>'));
check('useMemo skips recomputation when deps unchanged', memoComputations === 1);
check('useEffect skips re-execution when deps unchanged', effectRuns === 1 && effectCleanups === 0);

// Also test createDomHost against a minimal W3C Document adapter
class MockDomNode {
  constructor(tag, isText = false) {
    this.nodeType = isText ? 3 : 1;
    this.tagName = tag;
    this.nodeValue = isText ? tag : null;
    this.className = '';
    this.style = {};
    this.attrs = new Map();
    this.listeners = new Map();
    this.children = [];
    this.parentNode = null;
  }
  setAttribute(k, v) { this.attrs.set(k, v); }
  removeAttribute(k) { this.attrs.delete(k); }
  addEventListener(e, fn) { this.listeners.set(e, fn); }
  removeEventListener(e) { this.listeners.delete(e); }
  appendChild(c) { c.parentNode = this; this.children.push(c); return c; }
  removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) { this.children.splice(i, 1); c.parentNode = null; } }
  replaceChild(n, o) { const i = this.children.indexOf(o); if (i >= 0) { o.parentNode = null; n.parentNode = this; this.children[i] = n; } }
}
const mockDoc = {
  createElement: (t) => new MockDomNode(String(t).toUpperCase(), false),
  createTextNode: (txt) => new MockDomNode(String(txt), true),
};
const domContainer = mockDoc.createElement('div');
const domHost = createDomHost(mockDoc);
const domCore = await loadSoftshellCore({ maxNodes: 128 });
let bumpDom = null;
function DomWidget() {
  const [n, setN] = useState(10);
  bumpDom = setN;
  return h('button', { className: 'btn', onClick: () => setN((v) => v + 1) }, `n=${n}`);
}
const domApp = mountSync(h(DomWidget, null), domContainer, { core: domCore, host: domHost });
bumpDom(11);
check(
  'createDomHost executes browser DOM operations cleanly',
  domContainer.children.length === 1 &&
    domContainer.children[0].className === 'btn' &&
    domContainer.children[0].children[0].nodeValue === 'n=11' &&
    domApp.sealAudit()
);
domApp.unmount();
check('unmount cleans up host container', domContainer.children.length === 0);

// ── 4. N3a = 0 Sleeping Subtrees: 0 Hook Re-Evaluations & 0 DOM Mutations ──────────────────────
currentSection = 'n3a-zero-mutation-sleep';
const headerFiber = app.findFiberByComponent(StaticHeader);
const sidebarFiber = app.findFiberByComponent(StaticSidebar);
const headerDom = vhost.root.children[0].children[0];
const sidebarDom = vhost.root.children[0].children[2];

const hdrRendersBefore = staticHeaderRenders;
const sideRendersBefore = staticSidebarRenders;
vhost.resetStats();

for (let i = 1; i <= 25; i++) {
  setCountExternal(i);
}

check('StaticHeader (N3a=0) performed 0 component re-renders across 25 updates', staticHeaderRenders === hdrRendersBefore);
check('StaticSidebar (N3a=0, 64 children) performed 0 component re-renders across 25 updates', staticSidebarRenders === sideRendersBefore);
check('StaticHeader host subtree received 0 DOM mutations', vhost.mutationCount(headerDom) === 0 && headerFiber.renderCount === 1);
check('StaticSidebar host subtree received 0 DOM mutations', vhost.mutationCount(sidebarDom) === 0 && sidebarFiber.renderCount === 1);
check('only dirty text nodes mutated (0 element creates, 0 removes)', vhost.stats.creates === 0 && vhost.stats.removes === 0 && vhost.stats.textSets > 0);
check('useEffect ran & cleaned up deterministically on count changes', effectRuns === 26 && effectCleanups === 25);
check(
  'Section-4 hot-path heap and external disk ledgers stay strictly 0',
  app.core.stats().heapAllocHotPath === 0 && app.core.stats().externalDiskBytes === 0 && app.sealAudit()
);

// ── 5. Synchronized useRewind() Bit-Exact N2 Time-Scrubbing ────────────────────────────────────
currentSection = 'n2-rewind';
const rwCore = await loadSoftshellCore({ maxNodes: 256, n2FrameCap: 128 });
let rwSet = null;
let rwApi = null;
function RewindCounter() {
  const [val, setVal] = useState(100);
  const rw = useRewind();
  rwSet = setVal;
  rwApi = rw;
  return h('div', { className: 'rw' }, `val=${val};depth=${rw.depth}`);
}
const rwApp = mountSync(h(RewindCounter, null), null, { core: rwCore });
const anchorHtml = rwApp.toString();
const anchorNodeSnap = new Uint32Array(rwCore.nodeWords());
const anchorCellSnap = new Uint32Array(rwCore.cellWords());
const anchorChain = rwCore.frameHeader().chain;

for (const next of [101, 102, 103, 104, 105]) {
  rwSet(next);
}
check('forward commits advance state and N2 depth', rwApp.toString().includes('val=105') && rwApi.canRewind && rwApi.depth === 5 && rwCore.frameHeader().n2Depth === 5);

const rew2 = rwApi.rewind(2);
check('useRewind().rewind(2) restores exact intermediate UI state (val=103)', rew2 === 2 && rwApp.toString().includes('val=103') && rwApp.sealAudit());

const rewAll = rwApi.rewindToAnchor();
check('useRewind().rewindToAnchor() restores exact anchor HTML', rewAll === 3 && rwApp.toString() === anchorHtml);
check(
  'N2 rewind restores WASM Pass H node and cell slabs bit-for-bit (memcmp == 0)',
  equalUint32Arrays(anchorNodeSnap, rwCore.nodeWords()) &&
    equalUint32Arrays(anchorCellSnap, rwCore.cellWords()) &&
    rwCore.frameHeader().chain === anchorChain &&
    rwCore.sealAudit()
);

// ── 6. Isolated useN5Branch() Speculative UI Preview, Rollback & Commit ────────────────────────
currentSection = 'n5-speculative';
let n5Api = null;
let n5Set = null;
const n5Host = createVirtualHost();
const n5Shell = await createShell({ host: n5Host, maxNodes: 256 });
function SpeculativeBox() {
  const [price, setPrice] = useState(50);
  const n5 = useN5Branch();
  n5Set = setPrice;
  n5Api = n5;
  return h('div', { className: 'quote' }, `price=${price}`);
}
n5Shell.mount(h(SpeculativeBox, null));
const outerNodesBefore = new Uint32Array(n5Shell.core.nodeWords());
const outerCellsBefore = new Uint32Array(n5Shell.core.cellWords());
n5Host.resetStats();

const b1 = n5Api.begin();
n5Api.preview(b1, () => {
  n5Set(999);
});
const previewHtml = n5Api.renderPreview(b1);
check('N5 renderPreview reflects speculative state (price=999)', previewHtml === '<div class="quote">price=999</div>');
check('live outer DOM and WASM slabs experience 0 cross-talk during N5 preview',
  n5Shell.toString() === '<div id="softshell-root"><div class="quote">price=50</div></div>' &&
    n5Host.stats.mutations === 0 &&
    equalUint32Arrays(outerNodesBefore, n5Shell.core.nodeWords()) &&
    equalUint32Arrays(outerCellsBefore, n5Shell.core.cellWords())
);

const rbRc = n5Api.rollback(b1);
const stAfterRb = n5Shell.core.stats();
check(
  'N5 rollback releases all speculative slots cleanly (0 leaked slots, coalesced pool)',
  rbRc === 0 && stAfterRb.n5BranchesActive === 0 && stAfterRb.n5SlotsInUse === 0 &&
    stAfterRb.n5LeakedSlots === 0 && stAfterRb.n5FreelistFragments <= 1
);

const b2 = n5Api.begin();
n5Api.preview(b2, () => {
  n5Set(75);
});
const cmRc = n5Api.commit(b2);
const stAfterCm = n5Shell.core.stats();
check(
  'N5 commit promotes speculative state to outer DOM and seals IMP-9 with 0 leaked slots',
  cmRc === 1 && n5Shell.toString().includes('price=75') &&
    stAfterCm.n5SlotsInUse === 0 && stAfterCm.n5LeakedSlots === 0 && n5Shell.sealAudit()
);

// ── 7. liquidlight-bridge.mjs & softspace-port.mjs Integration ─────────────────────────────────
currentSection = 'liquidlight-and-softspace';
const driverLog = { invalidations: [], requests: 0, rewinds: 0 };
const recordingLiquidLightDriver = {
  core: {
    invalidateRect(x0, y0, x1, y1) {
      driverLog.invalidations.push([x0, y0, x1, y1]);
    },
  },
  request() {
    driverLog.requests++;
  },
  rewind() {
    driverLog.rewinds++;
    return 1;
  },
};

const bridge = createLiquidLightBridge({ driver: recordingLiquidLightDriver });
const pbitPort = createSoftspacePort({ program: 'pbit' });
const waterPort = createSoftspacePort({ program: 'water' });

check('SOFTSPACE_PROGRAMS catalog exposes canonical lowercase programs',
  ['pbit', 'water', 'beach', 'brot', 'fluid', 'denserender', 'computer', 'pricklypair', 'minefield', 'speedrunpapi']
    .every((k) => SOFTSPACE_PROGRAMS[k]?.name === k)
);

let setChromeText = null;
let setApertureA = null;
let setApertureB = null;
let bridgeRw = null;
let softspacePanelRenders = 0;

function CalmChrome() {
  const [txt, setTxt] = useState('calm');
  setChromeText = setTxt;
  bridgeRw = useRewind();
  return h('nav', null, txt);
}

function OpticalViewportA() {
  const [frame, setFrame] = useState(0);
  setApertureA = setFrame;
  const ll = useLiquidLight(bridge, { x: 16, y: 32, w: 320, h: 180, zLayer: 1 });
  return h('canvas', { 'data-ap': ll.apertureId, 'data-frame': frame });
}

function OpticalViewportB() {
  const [frame, setFrame] = useState(0);
  setApertureB = setFrame;
  const ll = useLiquidLight(bridge, { x: 360, y: 32, w: 240, h: 180, zLayer: 2 });
  return h('canvas', { 'data-ap': ll.apertureId, 'data-frame': frame });
}

function SoftspacePanel() {
  softspacePanelRenders++;
  const snap = useSoftspace(pbitPort, (s) => `${s.program}:t${s.tick}:v${s.value}`);
  return h('pre', { className: 'cavity' }, snap);
}

const integratedCore = await loadSoftshellCore({ maxNodes: 512 });
const integratedApp = mountSync(
  h('div', { className: 'workspace' },
    h(CalmChrome, null),
    h(OpticalViewportA, null),
    h(OpticalViewportB, null),
    h(SoftspacePanel, null)
  ),
  null,
  { core: integratedCore, bridge }
);

// Reset driver counters after initial mount registration
driverLog.invalidations.length = 0;
driverLog.requests = 0;
const ssRendersAfterMount = softspacePanelRenders;

// 1) Update non-aperture UI chrome -> MUST trigger 0 optical invalidations and 0 display requests!
setChromeText('still-calm');
check(
  'updating non-aperture UI chrome triggers 0 optical invalidations and 0 display requests',
  driverLog.invalidations.length === 0 && driverLog.requests === 0 && softspacePanelRenders === ssRendersAfterMount
);

// 2) Batched update to BOTH optical apertures -> MUST invalidate 2 rects and coalesce to STRICTLY 1 display opportunity!
integratedApp.batch(() => {
  setApertureA(1);
  setApertureB(1);
});
check(
  'two simultaneous aperture wakes invalidate exact rects and coalesce to 1 display opportunity',
  driverLog.invalidations.length === 2 &&
    JSON.stringify(driverLog.invalidations[0]) === '[16,32,336,212]' &&
    JSON.stringify(driverLog.invalidations[1]) === '[360,32,600,212]' &&
    driverLog.requests === 1
);

// 3) Advance pbit softspace port -> wakes SoftspacePanel with CELL_REGIME.PORT and 0 optical requests
const initialPbitChecksum = pbitPort.read().checksum;
const probe0 = pbitPort.probe(999999999999999n);
check('SoftspacePort.probe() resolves O(1) coordinate without waking UI',
  probe0.program === 'pbit' && typeof probe0.payload64 === 'bigint' && softspacePanelRenders === ssRendersAfterMount
);

pbitPort.step(7n);
const panelFiber = integratedApp.findFiberByComponent(SoftspacePanel);
const panelCell = integratedCore.readCell(panelFiber.nodeId);
check(
  'SoftspacePort.step() wakes bound component in CELL_REGIME.PORT with 0 stray display requests',
  softspacePanelRenders === ssRendersAfterMount + 1 &&
    integratedApp.toString().includes('pbit:t1:v7') &&
    panelCell.valid && panelCell.regime === CELL_REGIME.PORT && panelCell.portId === SOFTSPACE_PROGRAMS.pbit.id &&
    driverLog.requests === 1
);

pbitPort.rewind(1);
check(
  'SoftspacePort.rewind() restores exact initial cavity checksum and UI state',
  pbitPort.read().checksum === initialPbitChecksum && integratedApp.toString().includes('pbit:t0:v0')
);

waterPort.step(3);
check('PHASE_TRACK softspace program (water) advances cleanly', waterPort.read().n3a === N3A.PHASE_TRACK && waterPort.read().tick === 1);

// 4) Rewind via reconciler -> syncs 1:1 to liquidlight driver
bridgeRw.rewind(1);
check('N2 rewind synchronizes onto liquidlight bridge driver', driverLog.rewinds === 1 && bridge.stats.rewindsSynced === 1);

// Optional read-only check against sibling liquidlight 0-import WASM if present locally
const siblingLiquidLightWasm = new URL('../../liquidlight/wasm/liquidlight_core.wasm', import.meta.url);
if (existsSync(siblingLiquidLightWasm)) {
  const llBytes = readFileSync(siblingLiquidLightWasm);
  const llMod = new WebAssembly.Module(llBytes);
  check('sibling liquidlight_core.wasm validates with 0 imports alongside softshell.wasm',
    WebAssembly.validate(llBytes) && WebAssembly.Module.imports(llMod).length === 0
  );
}

// ── 8. CLI Smoke Tests & Fail-Closed IMP-9 Negative Control ────────────────────────────────────
currentSection = 'cli-and-tamper';
const cliWasmVerify = JSON.parse(execFileSync(process.execPath, [CLI_MJS, 'verify', '--backend', 'wasm'], { encoding: 'utf8' }));
check('CLI verify --backend wasm passes with 0 imports', cliWasmVerify.status === 'PASS' && cliWasmVerify.wasm_imports === 0);

if (existsSync(NATIVE_BIN)) {
  const cliAutoVerify = JSON.parse(execFileSync(process.execPath, [CLI_MJS, 'verify'], { encoding: 'utf8' }));
  check('CLI verify (native + wasm auto parity) passes', cliAutoVerify.status === 'PASS' && cliAutoVerify.native_wasm_parity === true);
}

const cliBenchLines = execFileSync(
  process.execPath,
  [CLI_MJS, 'bench', '--backend', 'wasm', '--nodes', '100,1000', '--frames', '16', '--dirty', '4'],
  { encoding: 'utf8' }
).trim().split('\n').map((l) => JSON.parse(l));
check(
  'CLI bench --backend wasm verifies >=96% sleep and exact N2 rewind',
  cliBenchLines.length === 2 && cliBenchLines.every((r) => r.rewind_exact === true && r.sleep_pct >= 96.0 && r.heap_alloc_hot_path === 0)
);

const cliDemoOut = execFileSync(process.execPath, [CLI_MJS, 'demo'], { encoding: 'utf8' });
check('CLI demo executes end-to-end cleanly', cliDemoOut.length > 0);

const initTmp = mkdtempSync(join(tmpdir(), 'softshell-init-'));
try {
  const targetApp = join(initTmp, 'sample-ui');
  const initRes = JSON.parse(execFileSync(process.execPath, [CLI_MJS, 'init', targetApp], { encoding: 'utf8' }));
  check(
    'CLI init scaffolds zero-dependency project files',
    initRes.status === 'OK' && existsSync(join(targetApp, 'package.json')) && existsSync(join(targetApp, 'index.mjs'))
  );
} finally {
  rmSync(initTmp, { recursive: true, force: true });
}

// Negative control (altered carrier bit refused fail-closed by Pass H CRC-17 & IMP-9 seal)
const nw = integratedCore.nodeWords();
nw[0] ^= 0x00000040;
const alteredRead = integratedCore.readNode(0);
const alteredSeal = integratedCore.sealAudit();
nw[0] ^= 0x00000040;
const restoredRead = integratedCore.readNode(0);
const restoredSeal = integratedCore.sealAudit();
check(
  'negative_control: single-bit carrier alteration refused fail-closed and restored cleanly',
  alteredRead.valid === false && alteredSeal === false && restoredRead.valid === true && restoredSeal === true
);

// ── 9. Domain-Merkle + Compiled-Focus O(1) Subtree Invalidation ────────────────────────────────
currentSection = 'merkle-focus';
let focusHookApi = null;
let setSiblingTick = null;
let quiescentPanelRenders = 0;

function QuiescentPanel({ rows }) {
  quiescentPanelRenders++;
  focusHookApi = useCompiledFocus();
  return h('section', { className: 'quiescent' },
    rows.map((r, i) => h('p', { key: i }, r))
  );
}

function ActiveTicker() {
  const [tick, setTick] = useState(0);
  setSiblingTick = setTick;
  return h('span', { className: 'ticker' }, `tick=${tick}`);
}

const focusRows = Array.from({ length: 32 }, (_, i) => `row-${i}`);
function FocusWorkspace() {
  return h('div', { className: 'focus-ws' },
    h(QuiescentPanel, { rows: focusRows }),
    h(ActiveTicker, null)
  );
}

const focusHost = createVirtualHost();
const focusApp = await mount(h(FocusWorkspace, null), null, { host: focusHost, maxNodes: 512 });
const qFiber = focusApp.findFiberByComponent(QuiescentPanel);
const qDom = focusHost.root.children[0].children[0];
const qDigest0 = focusApp.focus.digest(qFiber.nodeId);
const qHandle = focusHookApi.compile();
const slotRc = focusApp.focus.bindSlot(0, qFiber.nodeId);

check('domain_merkle subtree digest is nonzero and handle compiles cleanly',
  qDigest0 !== 0n && qHandle !== null && qHandle.expectedDigest === qDigest0 && slotRc === 0 &&
    focusApp.focus.verify(qHandle) && focusApp.focus.verifySlot(0)
);

const qRendersAfterMount = quiescentPanelRenders;
focusHost.resetStats();
for (let k = 1; k <= 10; k++) setSiblingTick(k);
focusApp.core.settle();
focusApp.update(h(FocusWorkspace, null));

check('quiescent subtree stays N3a=0 sleep across sibling updates and top-down update (0 renders, 0 DOM writes)',
  quiescentPanelRenders === qRendersAfterMount &&
    focusHost.mutationCount(qDom) === 0 &&
    focusApp.focus.digest(qFiber.nodeId) === qDigest0 &&
    focusApp.focus.verify(qHandle) &&
    focusApp.focus.verifySlot(0) &&
    focusApp.telemetry.merkleFocusSkips >= 1 &&
    focusApp.core.stats().focusHits >= 3
);

// Mutate a deep leaf inside QuiescentPanel directly in WASM -> digest MUST change & focus MUST miss closed!
const deepLeafNodeId = qFiber.children[0].children[15].nodeId;
focusApp.core.setState(deepLeafNodeId, 0xCAFEBABEn, 0xBEEF, N3A.DELTA_COMMIT);
focusApp.core.commit();
focusApp.core.settle();
check('deep descendant mutation invalidates root merkle digest and misses closed in O(1)',
  focusApp.focus.digest(qFiber.nodeId) !== qDigest0 &&
    focusApp.focus.verify(qHandle) === false &&
    focusApp.focus.verifySlot(0) === false &&
    focusApp.core.stats().focusMisses >= 2
);

// N2 involutory rewind of deep descendant restores exact merkle digest bit-for-bit!
focusApp.core.rewind(2);
check('N2 rewind restores exact domain-merkle subtree digest and compiled-focus hit',
  focusApp.focus.digest(qFiber.nodeId) === qDigest0 &&
    focusApp.focus.verify(qHandle) === true &&
    focusApp.focus.verifySlot(0) === true &&
    focusApp.focus.evictSlot(0) === 0 &&
    focusApp.focus.verifySlot(0) === false
);

// ── 10. SHA-Bit Anti-Bitdrift UI Header Seal (Fail-Closed) ─────────────────────────────────────
currentSection = 'header-seal';
let headerHookApi = null;
function SealedShell() {
  headerHookApi = useHeaderSeal();
  return h('div', { className: 'sealed' }, 'sealed');
}
const hdrApp = await mount(h(SealedShell, null), null, { maxNodes: 128 });
const ruleDigest = hdrApp.core.sha256('colony.softshell.rule-lock.v1');
const intentDigest = hdrApp.core.sha256('colony.softshell.original-intent.v1');
const contDigest = hdrApp.core.sha256('colony.softshell.continuity.v1');

check('unsealed header verify refuses fail-closed before pinning',
  headerHookApi.verify(ruleDigest, intentDigest, contDigest) === false &&
    headerHookApi.verify() === false
);
check('softshell_header_seal pins rule-lock + original-intent + continuity digests cleanly',
  headerHookApi.seal(ruleDigest, intentDigest, contDigest) === 0 &&
    headerHookApi.verify(ruleDigest, intentDigest, contDigest) === true &&
    headerHookApi.verify() === true &&
    hdrApp.core.stats().headerSealed === 1
);

// Candidate single-bit drift in each of the 3 digests refused fail-closed
const driftedRule = new Uint8Array(ruleDigest); driftedRule[0] ^= 0x01;
const driftedIntent = new Uint8Array(intentDigest); driftedIntent[16] ^= 0x80;
const driftedCont = new Uint8Array(contDigest); driftedCont[31] ^= 0x04;
check('candidate bit-drift in rule-lock, original-intent, or continuity refused fail-closed',
  headerHookApi.verify(driftedRule, intentDigest, contDigest) === false &&
    headerHookApi.verify(ruleDigest, driftedIntent, contDigest) === false &&
    headerHookApi.verify(ruleDigest, intentDigest, driftedCont) === false &&
    headerHookApi.seal(driftedRule, intentDigest, contDigest) < 0 &&
    headerHookApi.commitWithHeader(driftedRule, intentDigest, contDigest) < 0 &&
    headerHookApi.commitWithHeader(ruleDigest, intentDigest, contDigest) >= 0
);

// Resident single-bit tamper on SoftshellHeaderSeal slab refused fail-closed across transitions
const hWords = hdrApp.core.headerSealWords();
hWords[10] ^= 0x00000100;
const hdrTamperedVerify = headerHookApi.verify(ruleDigest, intentDigest, contDigest);
const hdrTamperedMutate = hdrApp.core.setState(0, 1234n, 0x1234, N3A.DELTA_COMMIT);
const hdrTamperedSeal = hdrApp.core.sealAudit();
hWords[10] ^= 0x00000100;
check('negative_control: resident header slab single-bit drift blocks verify, state transition, and seal audit',
  hdrTamperedVerify === false && hdrTamperedMutate === -5 && hdrTamperedSeal === false &&
    headerHookApi.verify(ruleDigest, intentDigest, contDigest) === true &&
    hdrApp.core.sealAudit() === true
);

// ── 11. Bounded <=64-Owner Sensitive-UI Capture Interlock Guard ─────────────────────────────────
currentSection = 'sensitive-ui-guard';
const guardBridge = createLiquidLightBridge();
let guardHookApi = null;
let toggleSensitive = null;

function SecretPanel() {
  const [shown, setShown] = useState(true);
  toggleSensitive = setShown;
  guardHookApi = useSensitiveGuard(7, shown);
  return h('section', { className: 'secret-panel' }, shown ? 'protected' : 'hidden');
}

const guardApp = await mount(h(SecretPanel, null), null, { maxNodes: 128, bridge: guardBridge });
check('useSensitiveGuard activates capture interlock on mount and blocks liquidlight capture',
  FOCUS_MAX_SLOTS === 64 && SENSITIVE_MAX_OWNERS === 64 &&
    guardHookApi.active() === true &&
    guardHookApi.count() === 1 &&
    guardHookApi.mask() === (1n << 7n) &&
    guardBridge.isCaptureBlocked(guardApp.core) === true
);

toggleSensitive(false);
check('releasing sensitive panel clears capture interlock cleanly with 0 active owners',
  guardHookApi.active() === false &&
    guardHookApi.count() === 0 &&
    guardHookApi.mask() === 0n &&
    guardBridge.isCaptureBlocked(guardApp.core) === false
);

// Acquire all 64 bounded owners (0..63) and refuse owner >= 64 fail-closed
let all64Ok = true;
for (let ow = 0; ow < 64; ow++) {
  if (guardApp.sensitiveGuard.acquire(ow) !== ow + 1) all64Ok = false;
}
const overflowAcq = guardApp.sensitiveGuard.acquire(64);
const overflowRel = guardApp.sensitiveGuard.release(64);
check('bounded 64-owner bitmask acquires 0..63 and refuses owner >= 64 fail-closed (0 dynamic alloc)',
  all64Ok &&
    guardApp.sensitiveGuard.count() === 64 &&
    guardApp.sensitiveGuard.mask() === 0xFFFFFFFFFFFFFFFFn &&
    overflowAcq < 0 && overflowRel < 0 &&
    guardApp.core.stats().heapAllocHotPath === 0
);

for (let ow = 0; ow < 64; ow++) guardApp.sensitiveGuard.release(ow);
check('releasing all 64 owners returns guard to inactive cleanly',
  guardApp.sensitiveGuard.active() === false && guardApp.sensitiveGuard.count() === 0
);

// Negative control: single-bit alteration on resident SoftshellSensitiveGuard fails closed to active === true
const gWords = guardApp.core.sensitiveGuardWords();
gWords[0] ^= 0x00000001;
const guardTamperedActive = guardApp.sensitiveGuard.active();
const guardTamperedAcq = guardApp.sensitiveGuard.acquire(0);
gWords[0] ^= 0x00000001;
check('negative_control: resident sensitive_ui_guard single-bit alteration fails closed to active',
  guardTamperedActive === true && guardTamperedAcq < 0 && guardApp.sensitiveGuard.active() === false
);

// Re-enable panel then unmount -> subscription cleanup releases owner automatically
toggleSensitive(true);
const activeBeforeUnmount = guardApp.sensitiveGuard.active();
guardApp.unmount();
check('unmounting sensitive component automatically releases its capture interlock owner',
  activeBeforeUnmount === true && guardApp.sensitiveGuard.active() === false && guardApp.sensitiveGuard.count() === 0
);

// ── Summary & Optional External Receipt Output ─────────────────────────────────────────────────
const passedCount = checks.filter((c) => c.ok).length;
const failedCount = checks.length - passedCount;
console.log(`\nSUMMARY verify_softshell passed=${passedCount}/${checks.length} failed=${failedCount} selftest_hash=${tripleParityHash}`);

if (OUT_PATH) {
  writeFileSync(
    OUT_PATH,
    JSON.stringify(
      {
        suite: 'verify_softshell.mjs',
        passed: failedCount === 0,
        total_checks: checks.length,
        passed_checks: passedCount,
        failed_checks: failedCount,
        wasm_bytes: wasmBytes.byteLength,
        wasm_imports: wasmImports.length,
        selftest_hash: tripleParityHash,
        checks,
      },
      null,
      2
    ) + '\n'
  );
}

process.exit(failedCount === 0 ? 0 : 1);
