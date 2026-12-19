// softspace-port.mjs — Uniform reactive port adapter for any softspace / softerspace program.
//
// Connects pbit, jolt, water, beach, brot, fluid, denserender, computer, pricklypair, minefield,
// or speedrunpapi (via 0-import WASM instance, native adapter, or deterministic in-process cavity)
// directly into softshell reactive components with N3a wake discipline and N2 rewind parity.

import { CELL_REGIME, N3A, NODE_FLAGS, encodeState64, hashValue16 } from './reconciler.mjs';

export const SOFTSPACE_PROGRAMS = Object.freeze({
  pbit: Object.freeze({
    id: 1,
    name: 'pbit',
    domain: 'petabit-sparse-manifold',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Arbitrary-petabit sparse Pass H manifold with Hilbert/Zeckendorf addressing',
  }),
  jolt: Object.freeze({
    id: 2,
    name: 'jolt',
    domain: 'reversible-compute-cavity',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Reversible softspace execution and tensor cavity',
  }),
  water: Object.freeze({
    id: 3,
    name: 'water',
    domain: 'shallow-water-wave',
    defaultWake: N3A.PHASE_TRACK,
    reversible: true,
    description: 'Reversible integer-phase water surface cavity',
  }),
  beach: Object.freeze({
    id: 4,
    name: 'beach',
    domain: 'coastal-optics-field',
    defaultWake: N3A.PHASE_TRACK,
    reversible: true,
    description: 'Coastal wave and shoreline optical cavity',
  }),
  brot: Object.freeze({
    id: 5,
    name: 'brot',
    domain: 'fractal-escape-manifold',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Fixed-boundary Mandelbrot / Julia complex manifold',
  }),
  fluid: Object.freeze({
    id: 6,
    name: 'fluid',
    domain: 'incompressible-lattice-fluid',
    defaultWake: N3A.PHASE_TRACK,
    reversible: true,
    description: 'Reversible lattice fluid transport cavity',
  }),
  denserender: Object.freeze({
    id: 7,
    name: 'denserender',
    domain: 'spectral-field-renderer',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Paired Pass H v2 sparse volumetric & spectral renderer',
  }),
  computer: Object.freeze({
    id: 8,
    name: 'computer',
    domain: 'reversible-isa-machine',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Reversible Pass H softspace virtual machine',
  }),
  pricklypair: Object.freeze({
    id: 9,
    name: 'pricklypair',
    domain: 'winding-chart-pairing',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Complex winding-chart pairing engine',
  }),
  minefield: Object.freeze({
    id: 10,
    name: 'minefield',
    domain: 'discrete-hazard-lattice',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Reversible discrete hazard-field lattice',
  }),
  speedrunpapi: Object.freeze({
    id: 11,
    name: 'speedrunpapi',
    domain: 'deterministic-replay-cavity',
    defaultWake: N3A.DELTA_COMMIT,
    reversible: true,
    description: 'Deterministic replay and N5 branch-search cavity',
  }),
});

function splitmix64(x) {
  let z = BigInt.asUintN(64, x + 0x9E3779B97F4A7C15n);
  z = BigInt.asUintN(64, (z ^ (z >> 30n)) * 0xBF58476D1CE4E5B9n);
  z = BigInt.asUintN(64, (z ^ (z >> 27n)) * 0x94D049BB133111EBn);
  return BigInt.asUintN(64, z ^ (z >> 31n));
}

export class SoftspacePort {
  #descriptor;
  #backend;
  #wasmInstance;
  #state;
  #history = [];
  #listeners = new Set();
  #bindings = []; // [{ core, nodeId }]
  #onStep;
  #onRewind;
  #onProbe;

  stats = {
    steps: 0,
    probes: 0,
    rewinds: 0,
    notifications: 0,
    sleepingNoOps: 0,
  };

  constructor({
    program = 'pbit',
    portId = null,
    backend = null,
    wasmInstance = null,
    initialState = null,
    onStep = null,
    onRewind = null,
    onProbe = null,
  } = {}) {
    const desc = SOFTSPACE_PROGRAMS[program] ?? {
      id: (portId ?? (hashValue16(program) & 0xFF)) || 99,
      name: String(program),
      domain: 'custom-softspace-cavity',
      defaultWake: N3A.DELTA_COMMIT,
      reversible: true,
      description: `Custom softspace port (${program})`,
    };
    this.#descriptor = desc;
    this.portId = (portId ?? desc.id) & 0xFF;
    this.program = desc.name;
    this.#backend = backend;
    this.#wasmInstance = wasmInstance;
    this.#onStep = onStep;
    this.#onRewind = onRewind;
    this.#onProbe = onProbe;
    this.#state = initialState ?? {
      program: desc.name,
      tick: 0,
      phase: 0,
      value: 0n,
      checksum: splitmix64(BigInt(desc.id)),
      n3a: N3A.SLEEP,
    };
  }

  get descriptor() { return this.#descriptor; }
  get historyDepth() { return this.#history.length; }

  read() {
    return this.#state;
  }

  /** Attaches this port to a SoftshellWasmCore node slot (sets SOFTSPACE flag and PORT regime). */
  attachToCore(core, nodeId, layout = null) {
    if (!core?.ready) return () => {};
    const node = core.readNode(nodeId);
    const flags = ((node.valid ? node.flags : 0) | NODE_FLAGS.MOUNTED | NODE_FLAGS.SOFTSPACE) & 0x7F;
    core.setProps(nodeId, node.valid ? node.propHash : hashValue16(this.program), flags);
    core.setLayout(
      nodeId,
      layout?.x ?? 0,
      layout?.y ?? 0,
      layout?.w ?? 0,
      layout?.h ?? 0,
      layout?.zLayer ?? 0,
      this.portId,
      CELL_REGIME.PORT
    );
    const binding = { core, nodeId };
    this.#bindings.push(binding);
    return () => {
      const idx = this.#bindings.indexOf(binding);
      if (idx >= 0) this.#bindings.splice(idx, 1);
    };
  }

  /** Subscribes a reactive listener (used by useSoftspace). Returns unsubscribe function. */
  subscribe(listener) {
    this.#listeners.add(listener);
    return () => this.#listeners.delete(listener);
  }

  #emit(prevState, nextState, wakeMode) {
    if (Object.is(prevState, nextState)) {
      this.stats.sleepingNoOps++;
      return;
    }
    const val64 = encodeState64(nextState.value ?? nextState.checksum ?? nextState.tick ?? 0);
    const sh16 = hashValue16(nextState);
    for (let i = 0; i < this.#bindings.length; i++) {
      const { core, nodeId } = this.#bindings[i];
      if (core?.ready) {
        core.setState(nodeId, val64, sh16, wakeMode);
      }
    }
    for (const fn of this.#listeners) {
      this.stats.notifications++;
      fn(nextState, wakeMode);
    }
  }

  /** Advances the attached softspace/softerspace program by one reversible step. */
  step(input = 1) {
    const prev = this.#state;
    let next;

    if (this.#onStep) {
      next = this.#onStep(prev, input, this.#wasmInstance ?? this.#backend);
    } else if (this.#backend && typeof this.#backend.step === 'function') {
      next = this.#backend.step(prev, input);
    } else {
      // Deterministic reversible integer-phase step (exact inverse via N2 history stack)
      const delta = typeof input === 'bigint' ? input : BigInt(Number.isFinite(Number(input)) ? Math.trunc(Number(input)) : 1);
      const nextTick = (prev.tick ?? 0) + 1;
      const nextPhase = ((prev.phase ?? 0) + Number(delta & 0xFFFFn)) & 0xFFFF;
      const nextValue = BigInt.asUintN(64, (prev.value ?? 0n) + delta);
      const nextChecksum = splitmix64(BigInt.asUintN(64, (prev.checksum ?? 0n) ^ nextValue ^ BigInt(nextTick)));
      next = {
        ...prev,
        tick: nextTick,
        phase: nextPhase,
        value: nextValue,
        checksum: nextChecksum,
        n3a: this.#descriptor.defaultWake,
      };
    }

    if (Object.is(next, prev)) {
      this.stats.sleepingNoOps++;
      return this.#state;
    }

    this.#history.push(prev);
    this.#state = next;
    this.stats.steps++;
    this.#emit(prev, next, next.n3a ?? this.#descriptor.defaultWake);
    return next;
  }

  /** O(1) coordinate probe (e.g., pbit coordinate, brot coordinate, fluid cell). */
  probe(coord = 0n) {
    this.stats.probes++;
    if (this.#onProbe) {
      return this.#onProbe(coord, this.#state, this.#wasmInstance ?? this.#backend);
    }
    if (this.#backend && typeof this.#backend.probe === 'function') {
      return this.#backend.probe(coord);
    }
    const c = BigInt.asUintN(64, BigInt(coord));
    const mixed = splitmix64(c ^ (this.#state.checksum ?? 0n) ^ BigInt(this.portId));
    return {
      program: this.program,
      portId: this.portId,
      coord: c,
      payload64: mixed,
      tick: this.#state.tick ?? 0,
      n3a: N3A.SLEEP,
    };
  }

  /** Rewinds the port state cleanly by `steps` (paired with softshell N2 rewind). */
  rewind(steps = 1) {
    let done = 0;
    const prev = this.#state;
    while (done < steps && this.#history.length > 0) {
      this.#state = this.#history.pop();
      done++;
    }
    if (done > 0) {
      if (this.#onRewind) this.#onRewind(done, this.#state, this.#wasmInstance ?? this.#backend);
      else if (this.#backend && typeof this.#backend.rewind === 'function') this.#backend.rewind(done);
      this.stats.rewinds += done;
      this.#emit(prev, this.#state, N3A.DELTA_COMMIT);
    }
    return done;
  }

  snapshot() {
    return {
      program: this.program,
      portId: this.portId,
      state: { ...this.#state },
      historyDepth: this.#history.length,
      stats: { ...this.stats },
    };
  }
}

export function createSoftspacePort(options = {}) {
  return new SoftspacePort(options);
}
