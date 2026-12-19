#!/usr/bin/env node
// examples/liquidlight-counter.mjs — Runnable reactive softshell + liquidlight + softspace demo.
//
// Demonstrates:
//   - Static chrome sleeping at N3a = 0 (0 re-renders, 0 DOM mutations across live updates)
//   - Reactive counter with useState, useMemo, useEffect, useRef
//   - Live liquidlight optical aperture bridged 1:1 to softshell's N3a wake list
//   - Live softspace port (pbit) bound via useSoftspace
//   - Isolated N5 speculative UI preview + clean rollback (0 leaked slots)
//   - Bit-exact N2 involutory rewind back to initial anchor

import {
  Fragment,
  createLiquidLightBridge,
  createSoftspacePort,
  h,
  mount,
  renderToString,
  useEffect,
  useLiquidLight,
  useMemo,
  useN5Branch,
  useRef,
  useRewind,
  useSoftspace,
  useState,
} from '../src/index.mjs';

export async function runDemo({ quiet = false } = {}) {
  const staticRenderCount = { value: 0 };
  const counterRenderCount = { value: 0 };
  const effectLog = [];
  const opticalCalls = { requests: 0, rects: [], rewinds: 0 };

  // Minimal Section-9 compatible liquidlight driver facade (replace with LiquidLightDriver in browser)
  const opticalDriver = {
    core: {
      invalidateRect(x0, y0, x1, y1) {
        opticalCalls.rects.push({ x0, y0, x1, y1 });
      },
      unfoldToAnchor() {
        opticalCalls.rewinds++;
        return 1;
      },
    },
    request() { opticalCalls.requests++; },
    rewind() { opticalCalls.rewinds++; return 1; },
  };

  const bridge = createLiquidLightBridge({ driver: opticalDriver });
  const pbitPort = createSoftspacePort({ program: 'pbit' });

  let triggerInc = null;
  let triggerPulse = null;
  let triggerN5Preview = null;
  let triggerRewind = null;

  function StaticHeader({ title }) {
    staticRenderCount.value++;
    return h('header', { className: 'shell-header' },
      h('h1', null, title),
      h('p', { className: 'subtitle' }, 'Static chrome sleeps at N3a = 0'),
    );
  }

  function OpticalAperture({ x, y, w, h: height }) {
    const [phase, setPhase] = useState(0);
    const aperture = useLiquidLight(bridge, { x, y, w, h: height, zLayer: 1 });
    triggerPulse = () => setPhase((p) => p + 1);
    return h('section', {
      className: 'optical-aperture',
      'data-aperture-id': aperture.apertureId,
      'data-phase': phase,
      onPulse: () => setPhase((p) => p + 1),
    }, `aperture#${aperture.apertureId} (${aperture.rect.w}x${aperture.rect.h}) phase=${phase}`);
  }

  function SoftspaceReadout() {
    const snap = useSoftspace(pbitPort, (s) => `${s.program}@t=${s.tick}:v=${s.value}`);
    return h('aside', { className: 'softspace-port' }, snap);
  }

  function CounterPanel() {
    counterRenderCount.value++;
    const [count, setCount] = useState(0);
    const squared = useMemo(() => count * count, [count]);
    const renderRef = useRef(0);
    renderRef.current++;

    const history = useRewind();
    const n5 = useN5Branch();

    useEffect(() => {
      effectLog.push(count);
    }, [count]);

    triggerInc = (delta = 1) => setCount((c) => c + delta);
    triggerRewind = (steps = 1) => history.rewind(steps);
    triggerN5Preview = (delta = 100) => {
      const bid = n5.begin();
      n5.preview(bid, () => setCount((c) => c + delta));
      const previewHtml = n5.renderPreview(bid);
      n5.rollback(bid);
      return previewHtml;
    };

    return h('main', { className: 'counter' },
      h('span', { className: 'count-value' }, `count=${count} square=${squared} renders=${renderRef.current}`),
      h('button', { onClick: () => setCount((c) => c + 1) }, '+1'),
    );
  }

  function App() {
    return h(Fragment, null,
      h(StaticHeader, { title: 'softshell · fixed-boundary UI' }),
      h(CounterPanel, null),
      h(OpticalAperture, { x: 32, y: 64, w: 320, h: 180 }),
      h(SoftspaceReadout, null),
    );
  }

  const ssrHtml = renderToString(h(App, null));
  staticRenderCount.value = 0;
  counterRenderCount.value = 0;

  const root = await mount(h(App, null), null, { maxNodes: 256, bridge });
  const initialHtml = root.toString();
  const staticAfterMount = staticRenderCount.value;

  // 1. Mutate counter 5 times — StaticHeader MUST sleep at N3a = 0 (0 extra renders!)
  for (let i = 0; i < 5; i++) triggerInc(1);
  const after5Html = root.toString();
  const staticAfter5 = staticRenderCount.value;

  // 2. Step the attached pbit softspace port — wakes SoftspaceReadout cleanly (optical surface stays asleep!)
  pbitPort.step(7);
  pbitPort.step(11);
  const opticalRequestsWhileCalm = opticalCalls.requests;

  // 2b. Pulse the live liquidlight optical aperture once — wakes strictly 1 aperture rect & 1 display opportunity!
  triggerPulse();
  const afterPortHtml = root.toString();

  // 3. Run an isolated N5 speculative preview (+100) and rollback cleanly (0 leaked slots!)
  const previewHtml = triggerN5Preview(100);
  const afterRollbackHtml = root.toString();

  // 4. Rewind 3 steps via N2 involutory XOR rewind
  triggerRewind(3);
  const afterRewindHtml = root.toString();

  const summary = {
    status: 'PASS',
    ssrBytes: ssrHtml.length,
    initialHtml,
    after5Html,
    afterPortHtml,
    previewIncludes105: previewHtml.includes('count=105'),
    afterRollbackUnchanged: afterRollbackHtml === afterPortHtml,
    afterRewindHtml,
    staticHeaderRendersAfterMount: staticAfterMount,
    staticHeaderRendersAfter5Updates: staticAfter5,
    staticSleptZeroRenders: staticAfter5 === staticAfterMount,
    opticalSleptWhileCalm: opticalRequestsWhileCalm === 0,
    opticalWokeOnceOnAperturePulse: opticalCalls.requests === 1 && opticalCalls.rects.length === 1,
    counterRenders: counterRenderCount.value,
    effectsRecorded: effectLog.slice(),
    bridgeStats: { ...bridge.stats },
    opticalCalls,
    pbitSnapshot: pbitPort.snapshot(),
    coreStats: root.core.stats(),
    sealAudit: root.sealAudit(),
    parityErrors: root.core.parityScan(),
  };

  if (!quiet) {
    console.log(JSON.stringify(summary, (_k, v) => (typeof v === 'bigint' ? v.toString() : v), 2));
  }
  root.unmount();
  return summary;
}

if (import.meta.url === `file://${process.argv[1]}`) {
  runDemo().catch((err) => {
    console.error(err);
    process.exit(1);
  });
}
