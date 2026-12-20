// index.mjs — softshell zero-dependency React-like reactive UI shell API.
//
// Exports:
//   Declarative VDOM & rendering: h, createElement, Fragment, mount, mountSync, createShell,
//                                 loadSoftshellCore, renderToString
//   Reactive hooks:               useState, useMemo, useEffect, useRef,
//                                 useSoftspace, useLiquidLight, useRewind, useN5Branch,
//                                 useCompiledFocus, useHeaderSeal, useSensitiveGuard
//   Core & bridges:               SoftshellWasmCore, createReconciler, createVirtualHost,
//                                 createLiquidLightBridge, createSoftspacePort,
//                                 SOFTSPACE_PROGRAMS, N3A, NODE_KIND, NODE_FLAGS, CELL_REGIME,
//                                 FOCUS_MAX_SLOTS, SENSITIVE_MAX_OWNERS

import {
  CELL_REGIME,
  FOCUS_MAX_SLOTS,
  Fragment,
  N3A,
  NODE_FLAGS,
  NODE_KIND,
  SENSITIVE_MAX_OWNERS,
  SoftshellWasmCore,
  createReconciler,
  createVirtualHost,
  escapeHtml,
  getActiveHookContext,
} from './reconciler.mjs';
import { LiquidLightBridge, createLiquidLightBridge } from './liquidlight-bridge.mjs';
import { SOFTSPACE_PROGRAMS, SoftspacePort, createSoftspacePort } from './softspace-port.mjs';

export {
  CELL_REGIME,
  FOCUS_MAX_SLOTS,
  Fragment,
  LiquidLightBridge,
  N3A,
  NODE_FLAGS,
  NODE_KIND,
  SENSITIVE_MAX_OWNERS,
  SOFTSPACE_PROGRAMS,
  SoftshellWasmCore,
  SoftspacePort,
  createLiquidLightBridge,
  createReconciler,
  createSoftspacePort,
  createVirtualHost,
};

// ── Declarative VNode Constructor ───────────────────────────────────────────────────────────────

export function h(type, props, ...children) {
  const flat = [];
  const push = (item) => {
    if (item === null || item === undefined || typeof item === 'boolean') return;
    if (Array.isArray(item)) {
      for (let i = 0; i < item.length; i++) push(item[i]);
    } else {
      flat.push(item);
    }
  };
  for (let i = 0; i < children.length; i++) push(children[i]);

  const normalizedProps = props ? { ...props } : {};
  if (flat.length === 1) normalizedProps.children = flat[0];
  else if (flat.length > 1) normalizedProps.children = flat;
  else if (props && 'children' in props) normalizedProps.children = props.children;

  return {
    $$typeof: 'softshell.vnode',
    type,
    props: normalizedProps,
  };
}

export const createElement = h;

// ── Synchronous Server / Headless HTML Serializer ───────────────────────────────────────────────

function depsEqual(a, b) {
  if (!a || !b || a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (!Object.is(a[i], b[i])) return false;
  }
  return true;
}

const VOID_TAGS = new Set([
  'area', 'base', 'br', 'col', 'embed', 'hr', 'img', 'input', 'link', 'meta', 'param', 'source', 'track', 'wbr',
]);

let SSR_ACTIVE = false;

export function renderToString(vnode) {
  const prevSsr = SSR_ACTIVE;
  SSR_ACTIVE = true;
  try {
    return renderNodeToString(vnode);
  } finally {
    SSR_ACTIVE = prevSsr;
  }
}

function renderNodeToString(vnode) {
  if (vnode === null || vnode === undefined || typeof vnode === 'boolean') return '';
  if (Array.isArray(vnode)) return vnode.map(renderNodeToString).join('');
  if (typeof vnode !== 'object') return escapeHtml(String(vnode));
  if (vnode.type === '#text') return escapeHtml(vnode.props?.text ?? '');
  if (vnode.type === Fragment) return renderNodeToString(vnode.props?.children);
  if (typeof vnode.type === 'function') {
    return renderNodeToString(vnode.type(vnode.props ?? {}));
  }
  const tag = String(vnode.type);
  const attrs = [];
  for (const [k, v] of Object.entries(vnode.props ?? {})) {
    if (k === 'children' || k === 'key' || k === 'ref' || k.startsWith('on')) continue;
    if (v === false || v === null || v === undefined) continue;
    const name = k === 'className' ? 'class' : k;
    if (v === true) attrs.push(name);
    else if (k === 'style' && typeof v === 'object') {
      const css = Object.entries(v)
        .map(([sk, sv]) => `${sk.replace(/[A-Z]/g, (m) => '-' + m.toLowerCase())}:${sv}`)
        .join(';');
      attrs.push(`style="${escapeHtml(css)}"`);
    } else {
      attrs.push(`${name}="${escapeHtml(String(v))}"`);
    }
  }
  const open = attrs.length ? `<${tag} ${attrs.join(' ')}>` : `<${tag}>`;
  if (VOID_TAGS.has(tag.toLowerCase())) return open;
  const inner = renderNodeToString(vnode.props?.children);
  return `${open}${inner}</${tag}>`;
}

// ── Reactive Hooks ──────────────────────────────────────────────────────────────────────────────

export function useState(initialValue) {
  if (SSR_ACTIVE) {
    const val = typeof initialValue === 'function' ? initialValue() : initialValue;
    return [val, () => {}];
  }
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const slot = ctx.getHookSlot(idx, () => ({
    kind: 'state',
    value: typeof initialValue === 'function' ? initialValue() : initialValue,
    setter: (next) => ctx.writeHookState(idx, next, N3A.DELTA_COMMIT),
  }));
  return [ctx.readHookValue(idx), slot.setter];
}

export function useMemo(factory, deps) {
  if (SSR_ACTIVE) return factory();
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const slot = ctx.getHookSlot(idx, () => ({
    kind: 'memo',
    deps: null,
    value: undefined,
    initialized: false,
  }));
  if (!slot.initialized || !deps || !depsEqual(slot.deps, deps)) {
    slot.value = factory();
    slot.deps = deps ? deps.slice() : null;
    slot.initialized = true;
  }
  return slot.value;
}

export function useEffect(effect, deps) {
  if (SSR_ACTIVE) return;
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const slot = ctx.getHookSlot(idx, () => ({
    kind: 'effect',
    deps: null,
    fn: null,
    cleanup: null,
    initialized: false,
  }));
  const shouldRun = !slot.initialized || !deps || !depsEqual(slot.deps, deps);
  if (shouldRun) {
    slot.fn = effect;
    slot.deps = deps ? deps.slice() : null;
    slot.initialized = true;
    ctx.queueEffect(slot);
  }
}

export function useRef(initialValue = null) {
  if (SSR_ACTIVE) return { current: initialValue };
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const slot = ctx.getHookSlot(idx, () => ({
    kind: 'ref',
    ref: { current: initialValue },
  }));
  return slot.ref;
}

export function useSoftspace(port, selector = (s) => s) {
  if (SSR_ACTIVE) return selector(port?.read?.() ?? null);
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const slot = ctx.getHookSlot(idx, () => {
    const initial = selector(port.read());
    const entry = { kind: 'softspace', value: initial, port, selector };
    const unbindCore = port.attachToCore(ctx.core, ctx.fiber.nodeId);
    const unsub = port.subscribe((nextState, wakeMode) => {
      const selected = entry.selector(nextState);
      ctx.writeHookState(idx, selected, wakeMode ?? N3A.DELTA_COMMIT);
    });
    ctx.fiber.subscriptions.push(unbindCore, unsub);
    return entry;
  });
  slot.selector = selector;
  return ctx.readHookValue(idx);
}

export function useLiquidLight(bridgeOrOptions, apertureRect = null) {
  if (SSR_ACTIVE) {
    return { apertureId: 0, rect: apertureRect ?? { x: 0, y: 0, w: 0, h: 0 }, invalidate: () => false, rewind: () => 0 };
  }
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const bridge = bridgeOrOptions instanceof LiquidLightBridge
    ? bridgeOrOptions
    : (ctx.getBridge() ?? createLiquidLightBridge(bridgeOrOptions ?? {}));
  const rect = apertureRect ?? (bridgeOrOptions instanceof LiquidLightBridge ? { x: 0, y: 0, w: 256, h: 256 } : bridgeOrOptions);

  const slot = ctx.getHookSlot(idx, () => {
    ctx.reconciler.attachBridge(bridge);
    const reg = bridge.registerAperture(ctx.core, ctx.fiber.nodeId, rect ?? {});
    ctx.fiber.subscriptions.push(() => bridge.unregisterAperture(ctx.fiber.nodeId));
    return { kind: 'liquidlight', bridge, reg };
  });

  if (rect) {
    slot.reg = slot.bridge.registerAperture(ctx.core, ctx.fiber.nodeId, rect);
  }

  return {
    apertureId: slot.reg.id,
    nodeId: ctx.fiber.nodeId,
    rect: { x: slot.reg.x, y: slot.reg.y, w: slot.reg.w, h: slot.reg.h, zLayer: slot.reg.zLayer },
    stats: slot.bridge.stats,
    invalidate: () => slot.bridge.invalidateAperture(ctx.fiber.nodeId),
    requestFrame: (canvas) => slot.bridge.requestDisplayOpportunity(canvas),
    rewind: (steps = 1) => ctx.reconciler.rewind(steps),
  };
}

export function useRewind() {
  if (SSR_ACTIVE) {
    return { epoch: 0, depth: 0, canRewind: false, anchor: () => 0, rewind: () => 0, rewindToAnchor: () => 0 };
  }
  const ctx = getActiveHookContext();
  const core = ctx.core;
  const reconciler = ctx.reconciler;
  const isPending = ctx.isForwardCommit;
  return {
    get epoch() {
      return core.frameHeader().epoch + (isPending() ? 1 : 0);
    },
    get depth() {
      return core.frameHeader().n2Depth + (isPending() ? 1 : 0);
    },
    get canRewind() {
      return (core.frameHeader().n2Depth + (isPending() ? 1 : 0)) > 0;
    },
    anchor: () => reconciler.anchor(),
    rewind: (steps = 1) => reconciler.rewind(steps),
    rewindToAnchor: () => reconciler.rewindToAnchor(),
  };
}

export function useN5Branch() {
  if (SSR_ACTIVE) {
    return {
      activeBranch: 0,
      begin: () => 0,
      preview: (_b, fn) => fn?.(),
      renderPreview: () => '',
      commit: () => 0,
      rollback: () => 0,
    };
  }
  const ctx = getActiveHookContext();
  return {
    activeBranch: ctx.getActiveN5Branch(),
    begin: () => ctx.reconciler.n5.begin(),
    preview: (branchId, fn) => ctx.reconciler.n5.preview(branchId, fn),
    renderPreview: (branchId) => ctx.reconciler.n5.renderPreview(branchId),
    commit: (branchId) => ctx.reconciler.n5.commit(branchId),
    rollback: (branchId) => ctx.reconciler.n5.rollback(branchId),
  };
}

export function useCompiledFocus(policyDigest = 0n) {
  if (SSR_ACTIVE) {
    return {
      nodeId: 0,
      digest: () => 0n,
      compile: () => null,
      verify: () => false,
      verifySubtree: () => false,
      bindSlot: () => -1,
      verifySlot: () => false,
    };
  }
  const ctx = getActiveHookContext();
  const nodeId = ctx.fiber.nodeId;
  const core = ctx.core;
  return {
    nodeId,
    digest: () => core.subtreeDigest(nodeId),
    compile: (pd = policyDigest) => core.focusCompile(nodeId, pd),
    verify: (handle) => core.focusVerify(handle),
    verifySubtree: (expectedDigest) => core.focusVerifySubtree(nodeId, expectedDigest),
    bindSlot: (slot, pd = policyDigest) => core.focusBindSlot(slot, nodeId, pd),
    verifySlot: (slot) => core.focusVerifySlot(slot),
  };
}

export function useHeaderSeal() {
  if (SSR_ACTIVE) {
    return {
      seal: () => -1,
      verify: () => false,
      commitWithHeader: () => -1,
      digest: () => null,
    };
  }
  const ctx = getActiveHookContext();
  const core = ctx.core;
  return {
    seal: (ruleLock, originalIntent, continuity) => core.headerSeal(ruleLock, originalIntent, continuity),
    verify: (ruleLock = null, originalIntent = null, continuity = null) =>
      core.headerVerify(ruleLock, originalIntent, continuity),
    commitWithHeader: (ruleLock, originalIntent, continuity) =>
      core.commitWithHeader(ruleLock, originalIntent, continuity),
    digest: () => core.headerSealDigest(),
  };
}

export function useSensitiveGuard(ownerId, enabled = true) {
  if (SSR_ACTIVE) {
    return {
      ownerId,
      active: () => Boolean(enabled),
      count: () => (enabled ? 1 : 0),
      mask: () => 0n,
      generation: () => 0n,
      acquire: () => -1,
      release: () => -1,
    };
  }
  const ctx = getActiveHookContext();
  const idx = ctx.nextHookIndex();
  const core = ctx.core;
  const slot = ctx.getHookSlot(idx, () => {
    const entry = { kind: 'sensitive_guard', ownerId, acquired: false };
    ctx.fiber.subscriptions.push(() => {
      if (entry.acquired) {
        core.sensitiveGuardRelease(entry.ownerId);
        entry.acquired = false;
      }
    });
    return entry;
  });

  if (slot.ownerId !== ownerId) {
    if (slot.acquired) {
      core.sensitiveGuardRelease(slot.ownerId);
      slot.acquired = false;
    }
    slot.ownerId = ownerId;
  }
  if (enabled && !slot.acquired) {
    const rc = core.sensitiveGuardAcquire(ownerId);
    if (rc < 0) {
      throw new Error(`softshell: sensitive_ui_guard acquire refused for owner ${ownerId} (rc=${rc})`);
    }
    slot.acquired = true;
  } else if (!enabled && slot.acquired) {
    core.sensitiveGuardRelease(ownerId);
    slot.acquired = false;
  }

  return {
    ownerId,
    active: () => core.sensitiveGuardActive(),
    count: () => core.sensitiveGuardCount(),
    mask: () => core.sensitiveGuardMask(),
    generation: () => core.sensitiveGuardGeneration(),
    acquire: (id = ownerId) => core.sensitiveGuardAcquire(id),
    release: (id = ownerId) => core.sensitiveGuardRelease(id),
  };
}

// ── Top-Level Mounting Helpers ──────────────────────────────────────────────────────────────────

export async function loadSoftshellCore(options = {}) {
  const core = await SoftshellWasmCore.instantiate(options.wasm ?? null);
  core.init(options);
  return core;
}

export function mountSync(vnode, container = null, options = {}) {
  if (!options.core?.ready) {
    throw new Error('softshell: mountSync requires an initialized options.core (use mount() for async auto-load)');
  }
  const reconciler = createReconciler({
    core: options.core,
    host: options.host ?? null,
    container,
    bridge: options.bridge ?? null,
  });
  reconciler.mount(vnode);
  return reconciler;
}

export async function mount(vnode, container = null, options = {}) {
  const core = options.core?.ready ? options.core : await loadSoftshellCore(options);
  return mountSync(vnode, container, { ...options, core });
}

export async function createShell(options = {}) {
  const core = await loadSoftshellCore(options);
  return createReconciler({
    core,
    host: options.host ?? null,
    container: options.container ?? null,
    bridge: options.bridge ?? null,
  });
}
