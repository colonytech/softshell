// reconciler.mjs — Zero-dependency O(dirty) N3a reactive reconciler bound directly to wasm/softshell.wasm.
//
// Works identically in browsers (real DOM) and Node.js (virtual host / SSR / headless tests).
// Enforces:
//   - 0-import freestanding wasm/softshell.wasm instantiation
//   - O(dirty) wake reconciliation via inline 2-bit N3a trits (0=SLEEP, 1=PHASE_TRACK, 2=DELTA_COMMIT, 3=DISCONTINUITY)
//   - 0 hook evaluations and 0 DOM mutations on N3a=0 sleeping subtrees
//   - Bit-exact N2 involutory XOR rewind synchronized across WASM slab and JS component hooks
//   - Isolated N5 speculative UI branches (preview / commit / rollback) with 0 leaked slots

export const N3A = Object.freeze({
  SLEEP: 0,
  PHASE_TRACK: 1,
  DELTA_COMMIT: 2,
  DISCONTINUITY: 3,
});

export const NODE_KIND = Object.freeze({
  VACUUM: 0,
  ELEMENT: 1,
  TEXT: 2,
  COMPONENT: 3,
  FRAGMENT: 4,
  SOFTSPACE: 5,
  LIQUIDLIGHT: 6,
  PORTAL: 7,
});

export const NODE_FLAGS = Object.freeze({
  MOUNTED: 0x01,
  APERTURE: 0x02,
  SOFTSPACE: 0x04,
  SUBTREE_HINT: 0x08,
  EFFECT: 0x10,
  N5_PROMOTED: 0x20,
  STATIC_LOCK: 0x40,
});

export const CELL_REGIME = Object.freeze({
  VACUUM: 0,
  STATE: 1,
  APERTURE: 2,
  PORT: 3,
});

export const NO_PARENT = 0xFFFFFFFF;
export const FOCUS_MAX_SLOTS = 64;
export const SENSITIVE_MAX_OWNERS = 64;
export const Fragment = Symbol.for('softshell.fragment');

const WASM_PAGE = 65536;

// ── Deterministic Value Hashing & 64-Bit Scalar Encoding ────────────────────────────────────────

export function hash32(str) {
  let h = 2166136261 >>> 0;
  for (let i = 0; i < str.length; i++) {
    h ^= str.charCodeAt(i);
    h = Math.imul(h, 16777619) >>> 0;
  }
  return h;
}

export function hashValue16(value) {
  if (value === null) return 0x0001;
  if (value === undefined) return 0x0002;
  const t = typeof value;
  if (t === 'number') {
    if (Number.isInteger(value) && value >= -2147483648 && value <= 2147483647) {
      return ((value >>> 0) ^ ((value >>> 16) & 0xFFFF)) & 0xFFFF;
    }
    return hash32(String(value)) & 0xFFFF;
  }
  if (t === 'bigint') {
    return Number((value ^ (value >> 16n) ^ (value >> 32n)) & 0xFFFFn);
  }
  if (t === 'boolean') return value ? 0x0011 : 0x0010;
  if (t === 'string') return hash32(value) & 0xFFFF;
  if (t === 'function') return hash32(value.name || 'fn') & 0xFFFF;
  if (t === 'object') {
    let h = 2166136261 >>> 0;
    const keys = Object.keys(value);
    for (let i = 0; i < keys.length; i++) {
      const k = keys[i];
      if (k === 'children') continue;
      h ^= hash32(k);
      h = Math.imul(h, 16777619) >>> 0;
      const v = value[k];
      h ^= typeof v === 'function' ? 0x55AA : hashValue16(v);
      h = Math.imul(h, 16777619) >>> 0;
    }
    return h & 0xFFFF;
  }
  return 0;
}

export function encodeState64(value) {
  if (typeof value === 'bigint') return BigInt.asUintN(64, value);
  if (typeof value === 'number') {
    if (Number.isSafeInteger(value)) return BigInt.asUintN(64, BigInt(value));
    const buf = new ArrayBuffer(8);
    const dv = new DataView(buf);
    dv.setFloat64(0, value, true);
    return dv.getBigUint64(0, true);
  }
  if (typeof value === 'boolean') return value ? 1n : 0n;
  if (value === null || value === undefined) return 0n;
  const s = typeof value === 'string' ? value : JSON.stringify(value) ?? '';
  const lo = BigInt(hash32(s));
  const hi = BigInt(hash32('ss:' + s + ':' + s.length));
  return (hi << 32n) | lo;
}

function shallowPropsEqual(a, b) {
  if (a === b) return true;
  if (!a || !b) return false;
  const ka = Object.keys(a);
  const kb = Object.keys(b);
  if (ka.length !== kb.length) return false;
  for (let i = 0; i < ka.length; i++) {
    const k = ka[i];
    if (!Object.prototype.hasOwnProperty.call(b, k)) return false;
    const va = a[k];
    const vb = b[k];
    if (k === 'children') {
      if (va === vb) continue;
      if (Array.isArray(va) && Array.isArray(vb) && va.length === vb.length) {
        let same = true;
        for (let j = 0; j < va.length; j++) {
          if (!Object.is(va[j], vb[j])) { same = false; break; }
        }
        if (same) continue;
      }
      return false;
    }
    if (!Object.is(va, vb)) return false;
  }
  return true;
}

// ── Freestanding 0-Import WASM Core Binding ─────────────────────────────────────────────────────

async function loadWasmBytes(source) {
  if (source instanceof WebAssembly.Module || source instanceof Uint8Array) return source;
  if (ArrayBuffer.isView(source)) return new Uint8Array(source.buffer, source.byteOffset, source.byteLength);
  if (source instanceof ArrayBuffer) return new Uint8Array(source);

  const url = source ? (source instanceof URL ? source : new URL(source, import.meta.url))
                     : new URL('../wasm/softshell.wasm', import.meta.url);

  if (url.protocol === 'file:') {
    const { readFile } = await import('node:fs/promises');
    return new Uint8Array(await readFile(url));
  }
  const resp = await fetch(url);
  if (!resp.ok) throw new Error(`softshell: failed to load wasm from ${url} (${resp.status})`);
  return new Uint8Array(await resp.arrayBuffer());
}

export class SoftshellWasmCore {
  #x;
  #memory;
  #cfgPtr;
  #scratchPtr;
  #arenaPtr;
  #arenaBytes = 0;
  ready = false;
  maxNodes = 0;

  static async instantiate(source = null) {
    const bytesOrMod = await loadWasmBytes(source);
    const module = bytesOrMod instanceof WebAssembly.Module
      ? bytesOrMod
      : await WebAssembly.compile(bytesOrMod);
    const imports = WebAssembly.Module.imports(module);
    if (imports.length !== 0) {
      throw new Error(`softshell: wasm/softshell.wasm MUST have 0 imports, found ${imports.length}`);
    }
    const instance = await WebAssembly.instantiate(module, {});
    return new SoftshellWasmCore(instance, module);
  }

  constructor(instance, module) {
    this.#x = instance.exports;
    this.#memory = instance.exports.memory;
    this.module = module;
    const base = (this.#x.__heap_base.value + 15) & ~15;
    this.#cfgPtr = base;          // 64 B config slot
    this.#scratchPtr = base + 64; // 384 B scratch (views, 32 B digests, focus handle, selftest report)
    this.#arenaPtr = base + 448;  // 16-byte aligned fixed-boundary slab arena
  }

  get exports() { return this.#x; }
  get memory() { return this.#memory; }
  get arenaBytes() { return this.#arenaBytes; }

  #ensure(bytes) {
    const have = this.#memory.buffer.byteLength;
    if (have < bytes) {
      this.#memory.grow(Math.ceil((bytes - have) / WASM_PAGE));
    }
  }

  #writeConfig({ maxNodes = 4096, n2FrameCap = 1024, n2DeltaCap = 0, n5SlotCap = 0, flags = 0, sealKey = [0n, 0n] } = {}) {
    this.#ensure(this.#arenaPtr);
    const dv = new DataView(this.#memory.buffer);
    const c = this.#cfgPtr;
    dv.setUint32(c + 0, maxNodes >>> 0, true);
    dv.setUint32(c + 4, n2FrameCap >>> 0, true);
    dv.setUint32(c + 8, n2DeltaCap >>> 0, true);
    dv.setUint32(c + 12, n5SlotCap >>> 0, true);
    dv.setUint32(c + 16, flags >>> 0, true);
    dv.setUint32(c + 20, 0, true);
    dv.setBigUint64(c + 24, BigInt.asUintN(64, sealKey[0] ?? 0n), true);
    dv.setBigUint64(c + 32, BigInt.asUintN(64, sealKey[1] ?? 0n), true);
  }

  init(options = {}) {
    this.#writeConfig(options);
    const need = Number(this.#x.ss_arena_bytes(this.#cfgPtr));
    if (!need) throw new Error('softshell: invalid arena configuration');
    this.#ensure(this.#arenaPtr + need);
    const rc = this.#x.ss_init(this.#arenaPtr, BigInt(need), this.#cfgPtr);
    if (rc !== 0) throw new Error(`softshell: ss_init failed (${rc})`);
    this.#arenaBytes = need;
    this.maxNodes = this.frameHeader().maxNodes;
    this.ready = true;
    return this;
  }

  mountNode(parentId = NO_PARENT, kind = NODE_KIND.ELEMENT, propHash = 0, stateHash = 0, stateVal = 0n, flags = 0) {
    const id = this.#x.ss_mount_node(
      parentId >>> 0,
      kind >>> 0,
      propHash & 0xFFFF,
      stateHash & 0xFFFF,
      BigInt.asUintN(64, BigInt(stateVal)),
      flags & 0x7F
    );
    if (id < 0) throw new Error(`softshell: ss_mount_node failed (${id})`);
    return id;
  }

  unmountNode(nodeId) {
    return this.#x.ss_unmount_node(nodeId >>> 0);
  }

  setState(nodeId, stateVal, stateHash, n3aMode = N3A.DELTA_COMMIT) {
    const val64 = (typeof stateVal === 'bigint' && stateVal >= 0n && stateVal <= 0xFFFFFFFFFFFFFFFFn)
      ? stateVal
      : BigInt.asUintN(64, BigInt(stateVal));
    return this.#x.ss_set_state(
      nodeId >>> 0,
      val64,
      stateHash & 0xFFFF,
      n3aMode & 3
    );
  }

  setProps(nodeId, propHash, flags = NODE_FLAGS.MOUNTED) {
    return this.#x.ss_set_props(nodeId >>> 0, propHash & 0xFFFF, flags & 0x7F);
  }

  setLayout(nodeId, x, y, w, h, zLayer = 0, portId = 0, cellRegime = CELL_REGIME.APERTURE) {
    return this.#x.ss_set_layout(
      nodeId >>> 0, x >>> 0, y >>> 0, w >>> 0, h >>> 0,
      zLayer >>> 0, portId >>> 0, cellRegime & 3
    );
  }

  setPhaseTrack(nodeId, phase, deltaPhase) {
    return this.#x.ss_set_phase_track(nodeId >>> 0, phase >>> 0, deltaPhase | 0);
  }

  markDirty(nodeId, n3aMode = N3A.DELTA_COMMIT) {
    return this.#x.ss_mark_dirty(nodeId >>> 0, n3aMode & 3);
  }

  commit() { return this.#x.ss_commit() >>> 0; }
  settle() { return this.#x.ss_settle() >>> 0; }

  committedCount() { return this.#x.ss_committed_count() >>> 0; }

  committedList() {
    const n = this.#x.ss_committed_count() >>> 0;
    if (n === 0) return new Uint32Array(0);
    return new Uint32Array(this.#memory.buffer, this.#x.ss_committed_list(), n);
  }

  committedN3a() {
    const n = this.#x.ss_committed_count() >>> 0;
    if (n === 0) return new Uint8Array(0);
    return new Uint8Array(this.#memory.buffer, this.#x.ss_committed_n3a(), n);
  }

  #readNodeViewAt(p) {
    const dv = new DataView(this.#memory.buffer);
    return {
      nodeId: dv.getUint32(p + 0, true),
      parentId: dv.getUint32(p + 4, true),
      kind: dv.getUint32(p + 8, true),
      propHash: dv.getUint32(p + 12, true),
      stateHash: dv.getUint32(p + 16, true),
      depth: dv.getUint32(p + 20, true),
      flags: dv.getUint32(p + 24, true),
      n3a: dv.getUint32(p + 28, true),
      epochTag: dv.getUint32(p + 32, true),
      valid: dv.getUint32(p + 36, true) === 1,
    };
  }

  #readCellViewAt(p) {
    const dv = new DataView(this.#memory.buffer);
    return {
      stateVal: dv.getBigUint64(p + 0, true),
      x: dv.getUint32(p + 8, true),
      y: dv.getUint32(p + 12, true),
      w: dv.getUint32(p + 16, true),
      h: dv.getUint32(p + 20, true),
      zLayer: dv.getUint32(p + 24, true),
      portId: dv.getUint32(p + 28, true),
      phase: dv.getUint32(p + 32, true),
      deltaPhase: dv.getInt32(p + 36, true),
      regime: dv.getUint32(p + 40, true),
      epochLo: dv.getUint32(p + 44, true),
      valid: dv.getUint32(p + 48, true) === 1,
    };
  }

  readNode(nodeId) {
    const rc = this.#x.ss_read_node(nodeId >>> 0, this.#scratchPtr);
    const v = this.#readNodeViewAt(this.#scratchPtr);
    if (rc !== 0) v.valid = false;
    return v;
  }

  readCell(nodeId) {
    const rc = this.#x.ss_read_cell(nodeId >>> 0, this.#scratchPtr);
    const v = this.#readCellViewAt(this.#scratchPtr);
    if (rc !== 0) v.valid = false;
    return v;
  }

  nodeHilbertKey(nodeId) {
    return this.#x.ss_node_hilbert_key(nodeId >>> 0);
  }

  anchor() { return this.#x.ss_anchor(); }
  rewind(steps = 1) { return this.#x.ss_rewind(steps >>> 0); }
  rewindToAnchor() { return this.#x.ss_rewind_to_anchor(); }

  n5Begin() { return this.#x.ss_n5_begin(); }
  n5SetState(branchId, nodeId, stateVal, stateHash, n3aMode = N3A.DELTA_COMMIT) {
    return this.#x.ss_n5_set_state(
      branchId | 0, nodeId >>> 0, BigInt.asUintN(64, BigInt(stateVal)),
      stateHash & 0xFFFF, n3aMode & 3
    );
  }
  n5SetLayout(branchId, nodeId, x, y, w, h, zLayer = 0, portId = 0, cellRegime = CELL_REGIME.APERTURE) {
    return this.#x.ss_n5_set_layout(
      branchId | 0, nodeId >>> 0, x >>> 0, y >>> 0, w >>> 0, h >>> 0,
      zLayer >>> 0, portId >>> 0, cellRegime & 3
    );
  }
  n5ReadNode(branchId, nodeId) {
    const rc = this.#x.ss_n5_read_node(branchId | 0, nodeId >>> 0, this.#scratchPtr);
    const v = this.#readNodeViewAt(this.#scratchPtr);
    if (rc !== 0) v.valid = false;
    return v;
  }
  n5ReadCell(branchId, nodeId) {
    const rc = this.#x.ss_n5_read_cell(branchId | 0, nodeId >>> 0, this.#scratchPtr);
    const v = this.#readCellViewAt(this.#scratchPtr);
    if (rc !== 0) v.valid = false;
    return v;
  }
  n5DirtyCount(branchId) { return this.#x.ss_n5_dirty_count(branchId | 0) >>> 0; }
  n5Commit(branchId) { return this.#x.ss_n5_commit(branchId | 0); }
  n5Rollback(branchId) { return this.#x.ss_n5_rollback(branchId | 0); }

  sealVerifyEnvelope() { return this.#x.ss_seal_verify_envelope() === 1; }
  sealAudit() { return this.#x.ss_seal_audit() === 1; }
  parityScan() { return this.#x.ss_parity_scan() >>> 0; }

  nodeWords() { return new Uint32Array(this.#memory.buffer, this.#x.ss_node_words(), this.maxNodes * 4); }
  cellWords() { return new Uint32Array(this.#memory.buffer, this.#x.ss_cell_words(), this.maxNodes * 8); }
  sealWords() { return new Uint32Array(this.#memory.buffer, this.#x.ss_seal_words(), 56); }
  headerSealWords() { return new Uint32Array(this.#memory.buffer, this.#x.ss_header_seal_words(), 40); }
  sensitiveGuardWords() { return new Uint32Array(this.#memory.buffer, this.#x.ss_sensitive_guard_words(), 12); }

  #decodeDigest32(input) {
    if (input instanceof Uint8Array) {
      if (input.byteLength !== 32) {
        throw new Error(`softshell: sha256 digest must be 32 bytes (got ${input.byteLength})`);
      }
      return input;
    }
    if (typeof input === 'string') {
      const hex = input.startsWith('0x') ? input.slice(2) : input;
      if (hex.length !== 64 || !/^[0-9a-fA-F]{64}$/.test(hex)) {
        throw new Error('softshell: sha256 hex digest must be 64 hex chars');
      }
      const out = new Uint8Array(32);
      for (let i = 0; i < 32; i++) {
        out[i] = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
      }
      return out;
    }
    throw new Error('softshell: expected 32-byte Uint8Array or 64-char hex digest');
  }

  #readFocusHandleAt(p) {
    const dv = new DataView(this.#memory.buffer);
    return {
      rootNodeId: dv.getUint32(p + 0, true),
      active: dv.getUint32(p + 4, true) === 1,
      expectedDigest: dv.getBigUint64(p + 8, true),
      policyDigest: dv.getBigUint64(p + 16, true),
      compiledEpoch: Number(dv.getBigUint64(p + 24, true)),
    };
  }

  #writeFocusHandleAt(p, handle) {
    const dv = new DataView(this.#memory.buffer);
    dv.setUint32(p + 0, (handle?.rootNodeId ?? 0) >>> 0, true);
    dv.setUint32(p + 4, handle?.active ? 1 : 0, true);
    dv.setBigUint64(p + 8, BigInt.asUintN(64, BigInt(handle?.expectedDigest ?? 0n)), true);
    dv.setBigUint64(p + 16, BigInt.asUintN(64, BigInt(handle?.policyDigest ?? 0n)), true);
    dv.setBigUint64(p + 24, BigInt.asUintN(64, BigInt(handle?.compiledEpoch ?? 0)), true);
  }

  sha256(input) {
    const bytes = typeof input === 'string'
      ? new TextEncoder().encode(input)
      : (input instanceof Uint8Array ? input : new Uint8Array(input));
    if (bytes.byteLength <= 320) {
      const msgPtr = this.#scratchPtr;
      const outPtr = this.#scratchPtr + 320;
      new Uint8Array(this.#memory.buffer, msgPtr, bytes.byteLength).set(bytes);
      this.#x.ss_sha256(msgPtr, bytes.byteLength >>> 0, outPtr);
      return new Uint8Array(this.#memory.buffer.slice(outPtr, outPtr + 32));
    }
    const needBase = (this.#arenaPtr + this.#arenaBytes + 15) & ~15;
    this.#ensure(needBase + bytes.byteLength + 32);
    const outPtr = needBase + bytes.byteLength;
    new Uint8Array(this.#memory.buffer, needBase, bytes.byteLength).set(bytes);
    this.#x.ss_sha256(needBase, bytes.byteLength >>> 0, outPtr);
    return new Uint8Array(this.#memory.buffer.slice(outPtr, outPtr + 32));
  }

  // ── Domain-Merkle + Compiled-Focus O(1) Subtree Invalidation ──

  subtreeDigest(nodeId) {
    return BigInt.asUintN(64, this.#x.ss_subtree_digest(nodeId >>> 0));
  }

  focusCompile(rootNodeId, policyDigest = 0n) {
    const rc = this.#x.ss_focus_compile(
      rootNodeId >>> 0,
      BigInt.asUintN(64, BigInt(policyDigest)),
      this.#scratchPtr
    );
    if (rc !== 0) return null;
    return this.#readFocusHandleAt(this.#scratchPtr);
  }

  focusVerify(handle) {
    if (!handle) return false;
    this.#writeFocusHandleAt(this.#scratchPtr, handle);
    return this.#x.ss_focus_verify(this.#scratchPtr) === 1;
  }

  focusVerifySubtree(rootNodeId, expectedDigest) {
    return this.#x.ss_focus_verify_subtree(
      rootNodeId >>> 0,
      BigInt.asUintN(64, BigInt(expectedDigest))
    ) === 1;
  }

  focusBindSlot(slot, rootNodeId, policyDigest = 0n) {
    return this.#x.ss_focus_bind_slot(
      slot >>> 0,
      rootNodeId >>> 0,
      BigInt.asUintN(64, BigInt(policyDigest))
    );
  }

  focusVerifySlot(slot) {
    return this.#x.ss_focus_verify_slot(slot >>> 0) === 1;
  }

  focusEvictSlot(slot) {
    return this.#x.ss_focus_evict_slot(slot >>> 0);
  }

  focusSlotView(slot) {
    const ptr = this.#x.ss_focus_slot_view(slot >>> 0);
    if (!ptr) return null;
    return this.#readFocusHandleAt(ptr);
  }

  // ── SHA-Bit Anti-Bitdrift UI Header Seal (Fail-Closed) ──

  headerSeal(ruleLock, originalIntent, continuity) {
    const r = this.#decodeDigest32(ruleLock);
    const i = this.#decodeDigest32(originalIntent);
    const c = this.#decodeDigest32(continuity);
    const p0 = this.#scratchPtr;
    const p1 = this.#scratchPtr + 32;
    const p2 = this.#scratchPtr + 64;
    const mem = new Uint8Array(this.#memory.buffer);
    mem.set(r, p0);
    mem.set(i, p1);
    mem.set(c, p2);
    return this.#x.softshell_header_seal(p0, p1, p2);
  }

  headerVerify(ruleLock = null, originalIntent = null, continuity = null) {
    if (ruleLock == null && originalIntent == null && continuity == null) {
      return this.#x.softshell_header_verify(0, 0, 0) === 1;
    }
    if (ruleLock == null || originalIntent == null || continuity == null) {
      return this.#x.softshell_header_verify(ruleLock ? this.#scratchPtr : 0, 0, 0) === 1;
    }
    const r = this.#decodeDigest32(ruleLock);
    const i = this.#decodeDigest32(originalIntent);
    const c = this.#decodeDigest32(continuity);
    const p0 = this.#scratchPtr;
    const p1 = this.#scratchPtr + 32;
    const p2 = this.#scratchPtr + 64;
    const mem = new Uint8Array(this.#memory.buffer);
    mem.set(r, p0);
    mem.set(i, p1);
    mem.set(c, p2);
    return this.#x.softshell_header_verify(p0, p1, p2) === 1;
  }

  commitWithHeader(ruleLock, originalIntent, continuity) {
    const r = this.#decodeDigest32(ruleLock);
    const i = this.#decodeDigest32(originalIntent);
    const c = this.#decodeDigest32(continuity);
    const p0 = this.#scratchPtr;
    const p1 = this.#scratchPtr + 32;
    const p2 = this.#scratchPtr + 64;
    const mem = new Uint8Array(this.#memory.buffer);
    mem.set(r, p0);
    mem.set(i, p1);
    mem.set(c, p2);
    return this.#x.ss_commit_with_header(p0, p1, p2);
  }

  headerSealDigest() {
    const ptr = this.#x.ss_header_seal_view();
    if (!ptr) return null;
    return new Uint8Array(this.#memory.buffer.slice(ptr + 112, ptr + 144));
  }

  // ── Bounded <=64-Owner Sensitive-UI Capture Interlock Guard ──

  sensitiveGuardAcquire(ownerId) {
    return this.#x.softshell_sensitive_guard_acquire(ownerId >>> 0);
  }

  sensitiveGuardRelease(ownerId) {
    return this.#x.softshell_sensitive_guard_release(ownerId >>> 0);
  }

  sensitiveGuardActive() {
    return this.#x.softshell_sensitive_guard_active() === 1;
  }

  sensitiveGuardMask() {
    return BigInt.asUintN(64, this.#x.softshell_sensitive_guard_mask());
  }

  sensitiveGuardCount() {
    return this.#x.softshell_sensitive_guard_count() >>> 0;
  }

  sensitiveGuardGeneration() {
    return BigInt.asUintN(64, this.#x.softshell_sensitive_guard_generation());
  }

  frameHeader() {
    const p = this.#x.ss_frame_header();
    const dv = new DataView(this.#memory.buffer);
    return {
      magic: dv.getUint32(p + 0, true),
      version: dv.getUint16(p + 4, true),
      headerBytes: dv.getUint16(p + 6, true),
      maxNodes: dv.getUint32(p + 8, true),
      mountedNodes: dv.getUint32(p + 12, true),
      committedDirty: dv.getUint32(p + 16, true),
      settledCount: dv.getUint32(p + 20, true),
      epoch: Number(dv.getBigInt64(p + 24, true)),
      tick: Number(dv.getBigUint64(p + 32, true)),
      n3a: [
        dv.getUint32(p + 40, true),
        dv.getUint32(p + 44, true),
        dv.getUint32(p + 48, true),
        dv.getUint32(p + 52, true),
      ],
      phaseTracked: dv.getUint32(p + 56, true),
      n2Depth: dv.getUint32(p + 60, true),
      n5Active: dv.getUint32(p + 64, true),
      flags: dv.getUint32(p + 68, true),
      sumNodes: [dv.getBigUint64(p + 72, true), dv.getBigUint64(p + 80, true)],
      sumCells: [dv.getBigUint64(p + 88, true), dv.getBigUint64(p + 96, true)],
      sealedBytes: Number(dv.getBigUint64(p + 104, true)),
      n5SlotsInUse: Number(dv.getBigUint64(p + 112, true)),
      chain: dv.getBigUint64(p + 120, true),
    };
  }

  stats() {
    const p = this.#x.ss_stats();
    const dv = new DataView(this.#memory.buffer);
    const u = (idx) => Number(dv.getBigUint64(p + idx * 8, true));
    const s = (idx) => Number(dv.getBigInt64(p + idx * 8, true));
    // Exact offsets matching SsStats in softshell_core.h
    return {
      maxNodes: u(0),
      mountedNodes: u(1),
      peakMountedNodes: u(2),
      totalMounts: u(3),
      totalUnmounts: u(4),
      bytesNodes: u(5),
      bytesCells: u(6),
      bytesWake: u(7),
      bytesN2Ring: u(8),
      bytesN5Pool: u(9),
      bytesArena: u(10),
      heapAllocHotPath: u(11),
      externalDiskBytes: u(12),
      epoch: s(13),
      lastDirtyCount: u(14),
      lastSettledCount: u(15),
      lastPhaseTracks: u(16),
      lastSleepingNodes: u(17),
      n3aCounts: [u(18), u(19), u(20), u(21)],
      // transitions[4][4] occupies indices 22..37
      totalCommits: u(38),
      totalDirtyNodes: u(39),
      sleepingNodesSkipped: u(40),
      n2FramesStored: u(41),
      n2DeltasStored: u(42),
      n2Rewinds: u(43),
      n2FramesRewound: u(44),
      n5BranchesActive: u(45),
      n5SlotsInUse: u(46),
      n5SlotsPeak: u(47),
      n5FreelistFragments: u(48),
      n5LeakedSlots: u(49),
      n5Commits: u(50),
      n5Rollbacks: u(51),
      sealCommits: u(52),
      parityFailures: u(53),
      focusHits: u(54),
      focusMisses: u(55),
      focusSubtreesSkipped: u(56),
      headerSealed: u(57),
      headerVerifies: u(58),
      headerDriftRefusals: u(59),
      sensitiveGuardActiveOwners: u(60),
      sensitiveGuardAcquires: u(61),
      sensitiveGuardReleases: u(62),
      sensitiveGuardGeneration: u(63),
    };
  }

  selftest(nNodes = 256, seed = 0x50F75E11C0DE0001n) {
    const n = Math.max(64, nNodes >>> 0);
    this.#writeConfig({ maxNodes: n, n2FrameCap: 256, n2DeltaCap: n * 4, n5SlotCap: 1024 });
    const need = Number(this.#x.ss_arena_bytes(this.#cfgPtr));
    this.#ensure(this.#arenaPtr + need);
    const rc = this.#x.ss_selftest(this.#arenaPtr, BigInt(need), n, BigInt.asUintN(64, BigInt(seed)), this.#scratchPtr);
    this.#arenaBytes = need;
    this.maxNodes = n;
    this.ready = true;
    const dv = new DataView(this.#memory.buffer);
    const p = this.#scratchPtr;
    const hash = dv.getUint32(p + 68, true);
    const sleepPermille = dv.getUint32(p + 72, true);
    return {
      status: rc === 0 && dv.getUint32(p + 0, true) === 1 ? 'PASS' : 'FAIL',
      backend: 'wasm32-simd128',
      passed: dv.getUint32(p + 0, true) === 1,
      n_nodes: dv.getUint32(p + 4, true),
      hilbert_errors: dv.getUint32(p + 8, true),
      zeckendorf_errors: dv.getUint32(p + 12, true),
      parity_errors: dv.getUint32(p + 16, true),
      vacuum_inv_errors: dv.getUint32(p + 20, true),
      wake_errors: dv.getUint32(p + 24, true),
      rewind_errors: dv.getUint32(p + 28, true),
      n5_errors: dv.getUint32(p + 32, true),
      n5_leaked_slots: dv.getUint32(p + 36, true),
      n5_freelist_fragments: dv.getUint32(p + 40, true),
      focus_errors: dv.getUint32(p + 88, true),
      header_seal_errors: dv.getUint32(p + 92, true),
      sensitive_guard_errors: dv.getUint32(p + 96, true),
      tamper_node: `${dv.getUint32(p + 44, true)}/${dv.getUint32(p + 48, true)}`,
      tamper_cell: `${dv.getUint32(p + 52, true)}/${dv.getUint32(p + 56, true)}`,
      tamper_seal: `${dv.getUint32(p + 60, true)}/${dv.getUint32(p + 64, true)}`,
      tamper_header: `${dv.getUint32(p + 100, true)}/${dv.getUint32(p + 104, true)}`,
      tamper_guard: `${dv.getUint32(p + 108, true)}/${dv.getUint32(p + 112, true)}`,
      selftest_hash: '0x' + hash.toString(16).padStart(8, '0'),
      sleep_pct: Number((sleepPermille / 10).toFixed(1)),
      resident_slab_bytes: Number(dv.getBigUint64(p + 80, true)),
      heap_alloc_hot_path: 0,
      external_disk_bytes: 0,
    };
  }
}

// ── Zero-Dependency Virtual Host (Headless / Node / Mutation-Auditable DOM) ─────────────────────

export function createVirtualHost() {
  const stats = {
    creates: 0,
    appends: 0,
    removes: 0,
    attrSets: 0,
    textSets: 0,
    mutations: 0,
    perNodeMutations: new Map(),
  };

  function bump(node, field) {
    stats[field]++;
    stats.mutations++;
    stats.perNodeMutations.set(node, (stats.perNodeMutations.get(node) ?? 0) + 1);
  }

  function makeNode(kind, tag, text = '') {
    return {
      nodeType: kind === 'text' ? 3 : 1,
      tagName: kind === 'text' ? '#text' : String(tag).toLowerCase(),
      attrs: Object.create(null),
      listeners: Object.create(null),
      children: [],
      parentNode: null,
      textContent: text,
      toHTML() {
        if (this.nodeType === 3) return escapeHtml(this.textContent);
        const attrPairs = Object.entries(this.attrs)
          .filter(([, v]) => v !== false && v !== null && v !== undefined)
          .map(([k, v]) => (v === true ? k : `${k}="${escapeHtml(String(v))}"`));
        const open = attrPairs.length ? `<${this.tagName} ${attrPairs.join(' ')}>` : `<${this.tagName}>`;
        const inner = this.children.map((c) => c.toHTML()).join('');
        return `${open}${inner}</${this.tagName}>`;
      },
      dispatch(eventType, payload = {}) {
        const fn = this.listeners[eventType];
        if (fn) return fn(payload);
        return undefined;
      },
    };
  }

  const root = makeNode('element', 'div');
  root.attrs.id = 'softshell-root';

  return {
    isVirtual: true,
    root,
    stats,
    createElement(tag) {
      const el = makeNode('element', tag);
      bump(el, 'creates');
      return el;
    },
    createText(text) {
      const tn = makeNode('text', '#text', String(text));
      bump(tn, 'creates');
      return tn;
    },
    setText(node, text) {
      const next = String(text);
      if (node.textContent === next) return false;
      node.textContent = next;
      bump(node, 'textSets');
      return true;
    },
    setProp(node, key, value, prevValue) {
      if (key === 'children' || key === 'key' || key === 'ref') return false;
      if (key.startsWith('on') && typeof value === 'function') {
        const ev = key.slice(2).toLowerCase();
        node.listeners[ev] = value;
        return false;
      }
      if (key.startsWith('on') && value == null) {
        const ev = key.slice(2).toLowerCase();
        delete node.listeners[ev];
        return false;
      }
      if (Object.is(value, prevValue)) return false;
      const attrName = key === 'className' ? 'class' : key;
      if (value === null || value === undefined || value === false) {
        if (!(attrName in node.attrs)) return false;
        delete node.attrs[attrName];
      } else {
        if (Object.is(node.attrs[attrName], value)) return false;
        node.attrs[attrName] = value;
      }
      bump(node, 'attrSets');
      return true;
    },
    appendChild(parent, child) {
      if (child.parentNode) {
        const idx = child.parentNode.children.indexOf(child);
        if (idx >= 0) child.parentNode.children.splice(idx, 1);
      }
      child.parentNode = parent;
      parent.children.push(child);
      bump(parent, 'appends');
    },
    removeChild(parent, child) {
      const idx = parent.children.indexOf(child);
      if (idx >= 0) {
        parent.children.splice(idx, 1);
        child.parentNode = null;
        bump(parent, 'removes');
      }
    },
    replaceChild(parent, nextChild, prevChild) {
      const idx = parent.children.indexOf(prevChild);
      if (idx >= 0) {
        prevChild.parentNode = null;
        nextChild.parentNode = parent;
        parent.children[idx] = nextChild;
        bump(parent, 'appends');
      } else {
        this.appendChild(parent, nextChild);
      }
    },
    mutationCount(node) {
      return stats.perNodeMutations.get(node) ?? 0;
    },
    resetStats() {
      stats.creates = stats.appends = stats.removes = stats.attrSets = stats.textSets = stats.mutations = 0;
      stats.perNodeMutations.clear();
    },
  };
}

export function createDomHost(doc = globalThis.document) {
  const stats = { creates: 0, appends: 0, removes: 0, attrSets: 0, textSets: 0, mutations: 0 };
  return {
    isVirtual: false,
    stats,
    createElement(tag) { stats.creates++; stats.mutations++; return doc.createElement(tag); },
    createText(text) { stats.creates++; stats.mutations++; return doc.createTextNode(String(text)); },
    setText(node, text) {
      const next = String(text);
      if (node.nodeValue === next) return false;
      node.nodeValue = next;
      stats.textSets++; stats.mutations++;
      return true;
    },
    setProp(node, key, value, prevValue) {
      if (key === 'children' || key === 'key' || key === 'ref') return false;
      if (key.startsWith('on')) {
        const ev = key.slice(2).toLowerCase();
        if (prevValue && typeof prevValue === 'function') node.removeEventListener(ev, prevValue);
        if (value && typeof value === 'function') node.addEventListener(ev, value);
        return false;
      }
      if (Object.is(value, prevValue)) return false;
      if (key === 'className') { node.className = value ?? ''; }
      else if (key === 'style' && typeof value === 'object' && value !== null) {
        Object.assign(node.style, value);
      } else if (value === null || value === undefined || value === false) {
        node.removeAttribute(key);
      } else {
        node.setAttribute(key, value === true ? '' : String(value));
      }
      stats.attrSets++; stats.mutations++;
      return true;
    },
    appendChild(parent, child) { parent.appendChild(child); stats.appends++; stats.mutations++; },
    removeChild(parent, child) { if (child.parentNode === parent) { parent.removeChild(child); stats.removes++; stats.mutations++; } },
    replaceChild(parent, nextChild, prevChild) { parent.replaceChild(nextChild, prevChild); stats.appends++; stats.mutations++; },
  };
}

export function escapeHtml(str) {
  return String(str)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

// ── Active Hook Context (bound during component execution) ──────────────────────────────────────

let ACTIVE_CTX = null;

export function getActiveHookContext() {
  if (!ACTIVE_CTX) {
    throw new Error('softshell: hooks may only be called inside a component render');
  }
  return ACTIVE_CTX;
}

// ── O(dirty) N3a Reconciler ─────────────────────────────────────────────────────────────────────

export function createReconciler({ core, host = null, container = null, bridge = null } = {}) {
  if (!core?.ready) throw new Error('softshell: createReconciler requires an initialized SoftshellWasmCore');
  const resolvedHost = host ?? (container && typeof container.appendChild === 'function' && typeof globalThis.document !== 'undefined'
    ? createDomHost(globalThis.document)
    : createVirtualHost());
  const resolvedContainer = container ?? resolvedHost.root;

  const fiberByNodeId = new Map();
  const dirtyFibers = new Set();
  const pendingEffects = [];
  const historyFrames = []; // synchronized 1:1 with WASM N2 commit epochs
  const n5Branches = new Map(); // branchId -> Map<fiber, Map<hookIndex, value>>

  let rootFiber = null;
  let batchDepth = 0;
  let activeN5Branch = 0;
  let inForwardCommit = false;
  let pendingDeltas = [];
  let attachedBridge = bridge ?? null;

  const telemetry = {
    commits: 0,
    componentRenders: 0,
    sleepingSubtreesSkipped: 0,
    merkleFocusSkips: 0,
    rewinds: 0,
    n5Commits: 0,
    n5Rollbacks: 0,
    perComponentRenders: new Map(),
  };

  function normalizeChildren(raw) {
    const out = [];
    const stack = Array.isArray(raw) ? raw : [raw];
    for (let i = 0; i < stack.length; i++) {
      const c = stack[i];
      if (c === null || c === undefined || typeof c === 'boolean') continue;
      if (Array.isArray(c)) {
        const nested = normalizeChildren(c);
        for (let j = 0; j < nested.length; j++) out.push(nested[j]);
      } else if (typeof c === 'object' && c.$$typeof === 'softshell.vnode') {
        out.push(c);
      } else {
        out.push({ $$typeof: 'softshell.vnode', type: '#text', props: { text: String(c) } });
      }
    }
    return out;
  }

  function allocateNodeId(parentFiber, vnode) {
    const parentId = parentFiber ? parentFiber.nodeId : NO_PARENT;
    const isText = vnode.type === '#text';
    const isFrag = vnode.type === Fragment;
    const isComp = typeof vnode.type === 'function';
    const kind = isText ? NODE_KIND.TEXT
      : isFrag ? NODE_KIND.FRAGMENT
      : isComp ? NODE_KIND.COMPONENT
      : NODE_KIND.ELEMENT;
    const flags = (isText || (!isComp && !isFrag)) ? NODE_FLAGS.STATIC_LOCK : 0;
    const propHash = hashValue16(vnode.props);
    const val64 = isText ? encodeState64(vnode.props.text) : 0n;
    return core.mountNode(parentId, kind, propHash, 0, val64, flags);
  }

  function getHostParent(fiber) {
    let p = fiber.parent;
    while (p) {
      if (p.hostNode && p.kind === NODE_KIND.ELEMENT) return p.hostNode;
      p = p.parent;
    }
    return resolvedContainer;
  }

  function runComponent(fiber, previewBranchId = 0) {
    const prevCtx = ACTIVE_CTX;
    let hookCursor = 0;
    const compName = fiber.type.name || 'Anonymous';
    if (!previewBranchId) {
      telemetry.componentRenders++;
      telemetry.perComponentRenders.set(compName, (telemetry.perComponentRenders.get(compName) ?? 0) + 1);
      fiber.renderCount++;
    }

    ACTIVE_CTX = {
      fiber,
      core,
      reconciler: api,
      previewBranchId,
      nextHookIndex: () => hookCursor++,
      getHookSlot(index, initFn) {
        if (index >= fiber.hooks.length) {
          fiber.hooks[index] = initFn();
        }
        return fiber.hooks[index];
      },
      readHookValue(index) {
        const slot = fiber.hooks[index];
        if (previewBranchId > 0) {
          const bMap = n5Branches.get(previewBranchId);
          const fMap = bMap?.get(fiber);
          if (fMap && fMap.has(index)) return fMap.get(index);
        }
        return slot.value;
      },
      writeHookState(index, nextOrFn, n3aMode = N3A.DELTA_COMMIT) {
        const slot = fiber.hooks[index];
        const curVal = activeN5Branch > 0
          ? (n5Branches.get(activeN5Branch)?.get(fiber)?.has(index)
              ? n5Branches.get(activeN5Branch).get(fiber).get(index)
              : slot.value)
          : slot.value;
        const nextVal = typeof nextOrFn === 'function' ? nextOrFn(curVal) : nextOrFn;
        if (Object.is(curVal, nextVal)) return;

        const val64 = encodeState64(nextVal);
        const sh16 = hashValue16(nextVal);

        if (activeN5Branch > 0) {
          let bMap = n5Branches.get(activeN5Branch);
          if (!bMap) { bMap = new Map(); n5Branches.set(activeN5Branch, bMap); }
          let fMap = bMap.get(fiber);
          if (!fMap) { fMap = new Map(); bMap.set(fiber, fMap); }
          fMap.set(index, nextVal);
          core.n5SetState(activeN5Branch, fiber.nodeId, val64, sh16, n3aMode);
          return;
        }

        pendingDeltas.push({ fiber, index, prevVal: slot.value, nextVal });
        slot.value = nextVal;
        core.setState(fiber.nodeId, val64, sh16, n3aMode);
        dirtyFibers.add(fiber);
        if (batchDepth === 0) flush();
      },
      queueEffect(slot) {
        if (!previewBranchId) pendingEffects.push(slot);
      },
      getActiveN5Branch: () => activeN5Branch,
      setActiveN5Branch: (bid) => { activeN5Branch = bid; },
      isForwardCommit: () => inForwardCommit,
      getBridge: () => attachedBridge,
    };

    try {
      return fiber.type(fiber.props);
    } finally {
      ACTIVE_CTX = prevCtx;
    }
  }

  function mountFiber(vnode, parentFiber, hostParent) {
    const nodeId = allocateNodeId(parentFiber, vnode);
    const isText = vnode.type === '#text';
    const isFrag = vnode.type === Fragment;
    const isComp = typeof vnode.type === 'function';
    const kind = isText ? NODE_KIND.TEXT
      : isFrag ? NODE_KIND.FRAGMENT
      : isComp ? NODE_KIND.COMPONENT
      : NODE_KIND.ELEMENT;

    const fiber = {
      nodeId,
      kind,
      type: vnode.type,
      props: vnode.props ?? {},
      parent: parentFiber,
      children: [],
      hostNode: null,
      hooks: [],
      renderCount: 0,
      unmounted: false,
      focusDigest: 0n,
      subscriptions: [],
    };
    fiberByNodeId.set(nodeId, fiber);

    if (isText) {
      fiber.hostNode = resolvedHost.createText(fiber.props.text ?? '');
      resolvedHost.appendChild(hostParent, fiber.hostNode);
      return fiber;
    }

    if (kind === NODE_KIND.ELEMENT) {
      const el = resolvedHost.createElement(fiber.type);
      fiber.hostNode = el;
      for (const [k, v] of Object.entries(fiber.props)) {
        resolvedHost.setProp(el, k, v, undefined);
      }
      if (fiber.props.ref && typeof fiber.props.ref === 'object') {
        fiber.props.ref.current = el;
      }
      resolvedHost.appendChild(hostParent, el);
      const kids = normalizeChildren(fiber.props.children);
      for (let i = 0; i < kids.length; i++) {
        fiber.children.push(mountFiber(kids[i], fiber, el));
      }
      return fiber;
    }

    if (isFrag) {
      const kids = normalizeChildren(fiber.props.children);
      for (let i = 0; i < kids.length; i++) {
        fiber.children.push(mountFiber(kids[i], fiber, hostParent));
      }
      return fiber;
    }

    // Component fiber
    const rendered = runComponent(fiber, 0);
    const kids = normalizeChildren(rendered);
    for (let i = 0; i < kids.length; i++) {
      fiber.children.push(mountFiber(kids[i], fiber, hostParent));
    }
    return fiber;
  }

  function unmountFiber(fiber, hostParent) {
    if (!fiber || fiber.unmounted) return;
    fiber.unmounted = true;
    for (let i = 0; i < fiber.subscriptions.length; i++) {
      try { fiber.subscriptions[i](); } catch { /* ignore */ }
    }
    fiber.subscriptions.length = 0;
    for (let i = 0; i < fiber.hooks.length; i++) {
      const h = fiber.hooks[i];
      if (h?.kind === 'effect' && typeof h.cleanup === 'function') {
        try { h.cleanup(); } catch { /* ignore */ }
        h.cleanup = null;
      }
    }
    const childHostParent = fiber.kind === NODE_KIND.ELEMENT ? fiber.hostNode : hostParent;
    for (let i = 0; i < fiber.children.length; i++) {
      unmountFiber(fiber.children[i], childHostParent);
    }
    fiber.children.length = 0;
    if (fiber.hostNode && hostParent) {
      resolvedHost.removeChild(hostParent, fiber.hostNode);
    }
    fiberByNodeId.delete(fiber.nodeId);
    core.unmountNode(fiber.nodeId);
  }

  function reconcileChildren(parentFiber, nextVNodes, hostParent, wokenIds, syncWasm = true) {
    const prev = parentFiber.children;
    const maxLen = Math.max(prev.length, nextVNodes.length);
    const nextFibers = [];

    for (let i = 0; i < maxLen; i++) {
      const oldF = prev[i];
      const newV = nextVNodes[i];

      if (!newV) {
        if (oldF) unmountFiber(oldF, hostParent);
        continue;
      }
      if (!oldF) {
        nextFibers.push(mountFiber(newV, parentFiber, hostParent));
        continue;
      }
      if (oldF.type !== newV.type || oldF.props?.key !== newV.props?.key) {
        unmountFiber(oldF, hostParent);
        nextFibers.push(mountFiber(newV, parentFiber, hostParent));
        continue;
      }

      // Same type: check N3a wake status & prop identity!
      if (oldF.kind === NODE_KIND.TEXT) {
        const nextText = newV.props?.text ?? '';
        if (oldF.props.text !== nextText) {
          oldF.props = newV.props;
          resolvedHost.setText(oldF.hostNode, nextText);
          if (syncWasm) {
            core.setState(oldF.nodeId, encodeState64(nextText), hashValue16(nextText), N3A.DELTA_COMMIT);
          }
        } else {
          telemetry.sleepingSubtreesSkipped++;
        }
        nextFibers.push(oldF);
        continue;
      }

      if (oldF.kind === NODE_KIND.ELEMENT) {
        const prevProps = oldF.props;
        const nextProps = newV.props ?? {};
        let propsChanged = false;
        const allKeys = new Set([...Object.keys(prevProps), ...Object.keys(nextProps)]);
        for (const k of allKeys) {
          if (k === 'children') continue;
          if (resolvedHost.setProp(oldF.hostNode, k, nextProps[k], prevProps[k])) {
            propsChanged = true;
          }
        }
        oldF.props = nextProps;
        if (propsChanged && syncWasm) {
          core.setProps(oldF.nodeId, hashValue16(nextProps), NODE_FLAGS.MOUNTED | NODE_FLAGS.STATIC_LOCK);
        }
        reconcileChildren(oldF, normalizeChildren(nextProps.children), oldF.hostNode, wokenIds, syncWasm);
        nextFibers.push(oldF);
        continue;
      }

      if (oldF.kind === NODE_KIND.FRAGMENT) {
        oldF.props = newV.props ?? {};
        reconcileChildren(oldF, normalizeChildren(oldF.props.children), hostParent, wokenIds, syncWasm);
        nextFibers.push(oldF);
        continue;
      }

      // Component fiber: STRICT N3a=0 SLEEP + O(1) MERKLE-FOCUS CHECK!
      // If props are shallow-equal AND this component was not woken by N3a AND its O(1)
      // domain-merkle subtree digest matches (when compiled), SKIP COMPLETELY!
      const isWoken = wokenIds.has(oldF.nodeId) || dirtyFibers.has(oldF);
      const propsEqual = shallowPropsEqual(oldF.props, newV.props ?? {});
      if (!isWoken && propsEqual) {
        if (oldF.focusDigest !== 0n) {
          if (core.focusVerifySubtree(oldF.nodeId, oldF.focusDigest)) {
            telemetry.sleepingSubtreesSkipped++;
            telemetry.merkleFocusSkips++;
            nextFibers.push(oldF);
            continue;
          }
          // Subtree digest drifted beneath this sleeping component (miss-closed -> reconcile)
        } else {
          // N3a = 0 SLEEP: 0 hook evaluations, 0 child visits, 0 DOM mutations!
          telemetry.sleepingSubtreesSkipped++;
          nextFibers.push(oldF);
          continue;
        }
      }

      oldF.props = newV.props ?? {};
      if (!propsEqual && syncWasm) {
        core.setProps(oldF.nodeId, hashValue16(oldF.props), NODE_FLAGS.MOUNTED);
      }
      wokenIds.delete(oldF.nodeId);
      dirtyFibers.delete(oldF);
      const rendered = runComponent(oldF, 0);
      reconcileChildren(oldF, normalizeChildren(rendered), hostParent, wokenIds, syncWasm);
      oldF.focusDigest = 0n;
      nextFibers.push(oldF);
    }

    parentFiber.children = nextFibers;
  }

  function runEffects() {
    while (pendingEffects.length > 0) {
      const slot = pendingEffects.shift();
      if (typeof slot.cleanup === 'function') {
        try { slot.cleanup(); } catch { /* ignore */ }
        slot.cleanup = null;
      }
      if (typeof slot.fn === 'function') {
        const cleanup = slot.fn();
        slot.cleanup = typeof cleanup === 'function' ? cleanup : null;
      }
    }
  }

  function flush() {
    if (!rootFiber) return 0;

    const deltasThisFrame = pendingDeltas;
    pendingDeltas = [];

    // Reconcile strictly the O(dirty) woken component fibers BEFORE the atomic WASM commit
    // so component state + child host text/prop updates seal together in ONE N2 frame & IMP-9 envelope.
    const wokenSet = new Set();
    const dirtyComponents = [];
    for (const f of dirtyFibers) {
      wokenSet.add(f.nodeId);
      if (f.kind === NODE_KIND.COMPONENT && !f.unmounted) dirtyComponents.push(f);
    }
    dirtyFibers.clear();

    inForwardCommit = true;
    try {
      for (let i = 0; i < dirtyComponents.length; i++) {
        const f = dirtyComponents[i];
        if (f.unmounted) continue;
        const rendered = runComponent(f, 0);
        reconcileChildren(f, normalizeChildren(rendered), getHostParent(f), wokenSet, true);
      }
    } finally {
      inForwardCommit = false;
    }

    const wokenCount = core.commit();
    const committedIds = new Uint32Array(core.committedList());
    const committedN3a = new Uint8Array(core.committedN3a());

    // Handle any external WASM-initiated wakes (e.g. N3a=1 PHASE_TRACK or direct core.markDirty)
    const externalWakes = [];
    for (let i = 0; i < committedIds.length; i++) {
      const id = committedIds[i];
      if (!wokenSet.has(id)) {
        const f = fiberByNodeId.get(id);
        if (f && f.kind === NODE_KIND.COMPONENT && !f.unmounted) externalWakes.push(f);
      }
    }
    if (externalWakes.length > 0) {
      const extSet = new Set(externalWakes.map((f) => f.nodeId));
      for (let i = 0; i < externalWakes.length; i++) {
        const f = externalWakes[i];
        const rendered = runComponent(f, 0);
        reconcileChildren(f, normalizeChildren(rendered), getHostParent(f), extSet, false);
      }
    }

    historyFrames.push({ epoch: core.frameHeader().epoch, deltas: deltasThisFrame });
    telemetry.commits++;

    runEffects();

    if (attachedBridge && typeof attachedBridge.onCommit === 'function') {
      attachedBridge.onCommit(committedIds, committedN3a, core);
    }
    return wokenCount;
  }

  function renderPreviewVNode(vnode, branchId) {
    if (vnode === null || vnode === undefined || typeof vnode === 'boolean') return '';
    if (typeof vnode !== 'object') return escapeHtml(String(vnode));
    if (vnode.type === '#text') return escapeHtml(vnode.props?.text ?? '');
    if (vnode.type === Fragment) {
      return normalizeChildren(vnode.props?.children).map((c) => renderPreviewVNode(c, branchId)).join('');
    }
    if (typeof vnode.type === 'function') {
      // Find mounted fiber matching this component type for N5 shadow hook lookup
      for (const f of fiberByNodeId.values()) {
        if (f.type === vnode.type && !f.unmounted) {
          const out = runComponent(f, branchId);
          return renderPreviewVNode(out, branchId);
        }
      }
      return '';
    }
    const attrs = Object.entries(vnode.props ?? {})
      .filter(([k, v]) => k !== 'children' && k !== 'key' && k !== 'ref' && !k.startsWith('on') && v !== false && v != null)
      .map(([k, v]) => `${k === 'className' ? 'class' : k}="${escapeHtml(String(v))}"`);
    const open = attrs.length ? `<${vnode.type} ${attrs.join(' ')}>` : `<${vnode.type}>`;
    const inner = normalizeChildren(vnode.props?.children).map((c) => renderPreviewVNode(c, branchId)).join('');
    return `${open}${inner}</${vnode.type}>`;
  }

  const api = {
    core,
    host: resolvedHost,
    container: resolvedContainer,
    telemetry,

    attachBridge(b) {
      attachedBridge = b;
      return api;
    },

    mount(vnode) {
      if (rootFiber) {
        unmountFiber(rootFiber, resolvedContainer);
        rootFiber = null;
      }
      rootFiber = mountFiber(vnode, null, resolvedContainer);
      core.commit();
      core.settle();
      core.anchor();
      for (const f of fiberByNodeId.values()) {
        if (f.kind === NODE_KIND.COMPONENT && !f.unmounted) {
          f.focusDigest = core.subtreeDigest(f.nodeId);
        }
      }
      historyFrames.length = 0;
      telemetry.commits++;
      runEffects();
      return api;
    },

    update(vnode) {
      if (!rootFiber) return api.mount(vnode);
      batchDepth++;
      try {
        reconcileChildren({ children: [rootFiber] }, [vnode], resolvedContainer, new Set());
      } finally {
        batchDepth--;
      }
      flush();
      return api;
    },

    unmount() {
      if (!rootFiber) return;
      unmountFiber(rootFiber, resolvedContainer);
      rootFiber = null;
      core.commit();
      historyFrames.length = 0;
    },

    batch(fn) {
      batchDepth++;
      try {
        return fn();
      } finally {
        batchDepth--;
        if (batchDepth === 0 && (dirtyFibers.size > 0 || pendingDeltas.length > 0)) {
          flush();
        }
      }
    },

    flush,

    anchor() {
      if (dirtyFibers.size > 0) flush();
      core.settle();
      const rc = core.anchor();
      if (rc === 0) historyFrames.length = 0;
      return rc;
    },

    rewind(steps = 1) {
      const rewound = core.rewind(steps);
      if (rewound <= 0) return rewound;

      const affectedFibers = new Set();
      let toPop = Math.min(rewound, historyFrames.length);
      while (toPop-- > 0) {
        const frame = historyFrames.pop();
        for (let i = frame.deltas.length - 1; i >= 0; i--) {
          const d = frame.deltas[i];
          d.fiber.hooks[d.index].value = d.prevVal;
          affectedFibers.add(d.fiber);
        }
      }

      // Sync ONLY the fibers whose state rewound onto the host DOM without mutating the rewound WASM slab!
      const woken = new Set();
      for (const f of affectedFibers) woken.add(f.nodeId);
      for (const f of affectedFibers) {
        if (f.unmounted) continue;
        const rendered = runComponent(f, 0);
        reconcileChildren(f, normalizeChildren(rendered), getHostParent(f), woken, false);
      }

      telemetry.rewinds++;
      runEffects();
      if (attachedBridge && typeof attachedBridge.onRewind === 'function') {
        attachedBridge.onRewind(rewound, core);
      }
      return rewound;
    },

    rewindToAnchor() {
      const depth = core.frameHeader().n2Depth;
      return depth > 0 ? api.rewind(depth) : 0;
    },

    n5: {
      begin() {
        const bid = core.n5Begin();
        if (bid < 1) throw new Error(`softshell: ss_n5_begin failed (${bid})`);
        n5Branches.set(bid, new Map());
        return bid;
      },
      preview(branchId, fn) {
        if (!n5Branches.has(branchId)) throw new Error(`softshell: unknown N5 branch ${branchId}`);
        const prev = activeN5Branch;
        activeN5Branch = branchId;
        try {
          return fn();
        } finally {
          activeN5Branch = prev;
        }
      },
      renderPreview(branchId) {
        if (!rootFiber) return '';
        return renderPreviewVNode({ $$typeof: 'softshell.vnode', type: rootFiber.type, props: rootFiber.props }, branchId);
      },
      commit(branchId) {
        const bMap = n5Branches.get(branchId);
        if (!bMap) return -1;
        const promotedDeltas = [];
        for (const [fiber, fMap] of bMap.entries()) {
          for (const [idx, val] of fMap.entries()) {
            promotedDeltas.push({ fiber, index: idx, prevVal: fiber.hooks[idx].value, nextVal: val });
            fiber.hooks[idx].value = val;
            dirtyFibers.add(fiber);
          }
        }
        n5Branches.delete(branchId);
        const promoted = core.n5Commit(branchId);
        if (promoted >= 0) {
          telemetry.n5Commits++;
          historyFrames.push({ epoch: core.frameHeader().epoch, deltas: promotedDeltas });
          const woken = new Set();
          for (const f of dirtyFibers) woken.add(f.nodeId);
          const list = Array.from(dirtyFibers);
          dirtyFibers.clear();
          for (let i = 0; i < list.length; i++) {
            const f = list[i];
            if (f.unmounted) continue;
            const rendered = runComponent(f, 0);
            reconcileChildren(f, normalizeChildren(rendered), getHostParent(f), woken, false);
          }
          runEffects();
        }
        return promoted;
      },
      rollback(branchId) {
        n5Branches.delete(branchId);
        const rc = core.n5Rollback(branchId);
        if (rc === 0) telemetry.n5Rollbacks++;
        return rc;
      },
    },

    findFiberByComponent(fn) {
      for (const f of fiberByNodeId.values()) {
        if (f.type === fn && !f.unmounted) return f;
      }
      return null;
    },

    focus: {
      digest(nodeId) { return core.subtreeDigest(nodeId); },
      compile(nodeId, policyDigest = 0n) { return core.focusCompile(nodeId, policyDigest); },
      verify(handle) { return core.focusVerify(handle); },
      verifySubtree(nodeId, expectedDigest) { return core.focusVerifySubtree(nodeId, expectedDigest); },
      bindSlot(slot, nodeId, policyDigest = 0n) { return core.focusBindSlot(slot, nodeId, policyDigest); },
      verifySlot(slot) { return core.focusVerifySlot(slot); },
      evictSlot(slot) { return core.focusEvictSlot(slot); },
    },

    header: {
      seal(ruleLock, originalIntent, continuity) { return core.headerSeal(ruleLock, originalIntent, continuity); },
      verify(ruleLock = null, originalIntent = null, continuity = null) {
        return core.headerVerify(ruleLock, originalIntent, continuity);
      },
      commitWithHeader(ruleLock, originalIntent, continuity) {
        return core.commitWithHeader(ruleLock, originalIntent, continuity);
      },
      digest() { return core.headerSealDigest(); },
    },

    sensitiveGuard: {
      acquire(ownerId) { return core.sensitiveGuardAcquire(ownerId); },
      release(ownerId) { return core.sensitiveGuardRelease(ownerId); },
      active() { return core.sensitiveGuardActive(); },
      mask() { return core.sensitiveGuardMask(); },
      count() { return core.sensitiveGuardCount(); },
      generation() { return core.sensitiveGuardGeneration(); },
    },

    sealAudit() { return core.sealAudit(); },
    stats() { return { core: core.stats(), reconciler: { ...telemetry }, host: { ...resolvedHost.stats } }; },
    toString() { return resolvedHost.isVirtual ? resolvedContainer.toHTML() : (resolvedContainer.innerHTML ?? ''); },
  };

  return api;
}
