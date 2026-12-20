#!/usr/bin/env node
// bin/softshell.mjs — Zero-dependency softshell CLI (verify | bench | demo | init).
//
// Automatically prefers the compiled native C11 binary (bin/softshell) when present and executable,
// and falls back seamlessly to the bundled freestanding 0-import wasm/softshell.wasm module.

import { accessSync, constants, existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { dirname, join, resolve } from 'node:path';
import { performance } from 'node:perf_hooks';
import { fileURLToPath } from 'node:url';

import { N3A, NODE_FLAGS, NODE_KIND, NO_PARENT, SoftshellWasmCore } from '../src/reconciler.mjs';
import { runDemo } from '../examples/liquidlight-counter.mjs';

const BIN_DIR = dirname(fileURLToPath(import.meta.url));
const PKG_ROOT = resolve(BIN_DIR, '..');
const NATIVE_BIN = join(BIN_DIR, 'softshell');
const WASM_PATH = new URL('../wasm/softshell.wasm', import.meta.url);

function hasNativeBin() {
  try {
    accessSync(NATIVE_BIN, constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function parseArgs(argv) {
  const args = { cmd: argv[0] || 'verify', backend: 'auto', nodes: 256, dirty: 4, frames: 200, seed: '0x50F75E11C0DE0001', dir: '.', scales: [100, 1000, 10000, 100000] };
  for (let i = 1; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--backend' && i + 1 < argv.length) args.backend = argv[++i];
    else if (a === '--nodes' && i + 1 < argv.length) {
      const val = argv[++i];
      if (val.includes(',')) args.scales = val.split(',').map((s) => Number(s.trim())).filter((n) => n >= 16);
      else args.nodes = Number(val);
    } else if (a === '--dirty' && i + 1 < argv.length) args.dirty = Number(argv[++i]);
    else if (a === '--frames' && i + 1 < argv.length) args.frames = Number(argv[++i]);
    else if (a === '--seed' && i + 1 < argv.length) args.seed = argv[++i];
    else if (!a.startsWith('-')) args.dir = a;
  }
  return args;
}

async function runWasmVerify(nodes, seed) {
  const core = await SoftshellWasmCore.instantiate(WASM_PATH);
  const imports = WebAssembly.Module.imports(core.module).length;
  const rep = core.selftest(nodes, BigInt(seed));
  return { ...rep, wasm_imports: imports };
}

function runNativeCommand(subcmd, extraArgs = []) {
  const out = execFileSync(NATIVE_BIN, [subcmd, ...extraArgs], { encoding: 'utf8' });
  return out.trim();
}

async function cmdVerify(args) {
  const useNative = args.backend === 'native' || (args.backend === 'auto' && hasNativeBin());
  const wasmRep = await runWasmVerify(args.nodes, args.seed);

  if (useNative && hasNativeBin()) {
    const raw = runNativeCommand('verify', ['--nodes', String(args.nodes), '--seed', String(args.seed)]);
    const natRep = JSON.parse(raw);
    const parity = natRep.selftest_hash === wasmRep.selftest_hash;
    const combined = {
      ...natRep,
      wasm_imports: wasmRep.wasm_imports,
      wasm_selftest_hash: wasmRep.selftest_hash,
      native_wasm_parity: parity,
      status: natRep.status === 'PASS' && wasmRep.status === 'PASS' && parity ? 'PASS' : 'FAIL',
    };
    console.log(JSON.stringify(combined));
    process.exit(combined.status === 'PASS' ? 0 : 1);
  }

  console.log(JSON.stringify(wasmRep));
  process.exit(wasmRep.status === 'PASS' ? 0 : 1);
}

async function runWasmBenchScale(nNodes, dirtyK, frames) {
  const core = await SoftshellWasmCore.instantiate(WASM_PATH);
  const n2DeltaCap = Math.max(16384, (frames + 16) * (dirtyK * 2 + 8));
  core.init({
    maxNodes: nNodes,
    n2FrameCap: frames + 16,
    n2DeltaCap,
    n5SlotCap: 2048,
    sealKey: [0x50F75E11BEEF0001n, 0x9E3779B97F4A7C15n],
  });

  core.mountNode(NO_PARENT, NODE_KIND.COMPONENT, 1, 1, 1n, 0);
  for (let i = 1; i < nNodes; i++) {
    core.mountNode((i - 1) >> 2, NODE_KIND.ELEMENT, i & 0xFFFF, 0, BigInt(i), NODE_FLAGS.STATIC_LOCK);
  }
  core.commit();
  core.settle();
  core.anchor();
  const anchorChain = core.frameHeader().chain;

  // Warmup
  for (let w = 0; w < 8; w++) {
    for (let j = 0; j < dirtyK; j++) {
      const id = (w * 37 + j * 13) % nNodes;
      core.setState(id, BigInt(w * 100 + j + 1), (w + j) & 0xFFFF, N3A.DELTA_COMMIT);
    }
    core.commit();
  }
  core.rewind(8);

  const t0 = performance.now();
  let totalWoken = 0;
  let totalSleep = 0;
  for (let f = 0; f < frames; f++) {
    for (let j = 0; j < dirtyK; j++) {
      const id = (f * 97 + j * 53) % nNodes;
      const v = (BigInt(f + 1) << 16n) ^ BigInt(j + 1);
      core.setState(id, v, Number(v & 0xFFFFn), N3A.DELTA_COMMIT);
    }
    totalWoken += core.commit();
    totalSleep += core.frameHeader().n3a[N3A.SLEEP];
  }
  const dtMs = performance.now() - t0;

  const rt0 = performance.now();
  const rewound = core.rewindToAnchor();
  const rdtMs = performance.now() - rt0;

  const rewindExact = rewound === frames && core.frameHeader().chain === anchorChain && core.sealAudit();
  const st = core.stats();
  return {
    backend: 'wasm32-simd128',
    mounted_nodes: nNodes,
    dirty_per_frame: dirtyK,
    frames,
    us_per_frame: Number(((dtMs * 1000) / frames).toFixed(3)),
    ns_per_dirty_node: Number(((dtMs * 1e6) / Math.max(1, totalWoken)).toFixed(1)),
    sleep_pct: Number(((100 * totalSleep) / (frames * nNodes)).toFixed(3)),
    rewind_us_total: Number((rdtMs * 1000).toFixed(3)),
    rewind_exact: rewindExact,
    bytes_nodes: st.bytesNodes,
    bytes_cells: st.bytesCells,
    bytes_arena: st.bytesArena,
    heap_alloc_hot_path: st.heapAllocHotPath,
    external_disk_bytes: st.externalDiskBytes,
    chain: '0x' + core.frameHeader().chain.toString(16).padStart(16, '0'),
  };
}

async function cmdBench(args) {
  const useNative = args.backend === 'native' || (args.backend === 'auto' && hasNativeBin());
  if (useNative && hasNativeBin()) {
    const out = runNativeCommand('bench', ['--dirty', String(args.dirty), '--frames', String(args.frames)]);
    console.log(out);
    return;
  }
  let ok = true;
  for (const n of args.scales) {
    const dk = Math.max(1, Math.min(args.dirty, Math.floor(n / 25)));
    const row = await runWasmBenchScale(n, dk, args.frames);
    if (!row.rewind_exact) ok = false;
    console.log(JSON.stringify(row));
  }
  process.exit(ok ? 0 : 1);
}

async function cmdDemo() {
  const summary = await runDemo({ quiet: false });
  process.exit(summary.sealAudit && summary.staticSleptZeroRenders && summary.parityErrors === 0 ? 0 : 1);
}

function cmdInit(args) {
  const targetDir = resolve(process.cwd(), args.dir === '.' ? 'softshell-app' : args.dir);
  if (!existsSync(targetDir)) mkdirSync(targetDir, { recursive: true });

  const pkgJson = {
    name: 'softshell-app',
    version: '0.1.0',
    type: 'module',
    scripts: {
      start: 'node index.mjs',
    },
    dependencies: {
      '@colonytech/softshell': 'git+https://git.colony.technology/softshell.git',
    },
  };

  const entryMjs = `import { h, mount, useState, useRewind, useN5Branch } from '@colonytech/softshell';

function App() {
  const [count, setCount] = useState(0);
  const history = useRewind();
  const n5 = useN5Branch();
  return h('main', { className: 'softshell-app' },
    h('h1', null, 'softshell reactive counter'),
    h('p', null, \`count = \${count} (epoch \${history.epoch})\`),
    h('button', { onClick: () => setCount((c) => c + 1) }, '+1'),
    h('button', { onClick: () => history.rewind(1) }, 'Rewind'),
    h('button', {
      onClick: () => {
        const b = n5.begin();
        n5.preview(b, () => setCount((c) => c + 10));
        n5.rollback(b);
      },
    }, 'Speculate +10 & Rollback'),
  );
}

const root = await mount(h(App, null));
console.log(root.toString());
`;

  writeFileSync(join(targetDir, 'package.json'), JSON.stringify(pkgJson, null, 2) + '\n');
  writeFileSync(join(targetDir, 'index.mjs'), entryMjs);
  console.log(JSON.stringify({ status: 'OK', created: targetDir, files: ['package.json', 'index.mjs'] }));
}

function usage() {
  console.log(`softshell — fixed-boundary-cost reactive UI shell (C11 / 0-import WASM / ESM)

Usage:
  softshell verify [--nodes N] [--seed S] [--backend auto|native|wasm]
  softshell bench  [--dirty K] [--frames F] [--nodes 100,1000,10000,100000] [--backend auto|native|wasm]
  softshell demo
  softshell init [dir]

Package root: ${PKG_ROOT}`);
}

const args = parseArgs(process.argv.slice(2));
switch (args.cmd) {
  case 'verify':
  case 'selftest':
    await cmdVerify(args);
    break;
  case 'bench':
    await cmdBench(args);
    break;
  case 'demo':
    await cmdDemo();
    break;
  case 'init':
    cmdInit(args);
    break;
  case '-h':
  case '--help':
  case 'help':
    usage();
    break;
  default:
    console.error(`softshell: unknown command '${args.cmd}'`);
    usage();
    process.exit(2);
}
