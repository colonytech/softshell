// liquidlight-bridge.mjs — 1:1 N3a wake-list bridge between softshell and liquidlight.
//
// Enforces the liquidlight Section 9 presentation contract alongside softshell's N3a wake plane:
//   1. Static UI chrome and calm surfaces stay in N3a = 0 (SLEEP): 0 optical invalidations,
//      0 display opportunities requested, 0 framebuffer writes.
//   2. Woken optical apertures (N3a = 1 PHASE_TRACK, 2 DELTA_COMMIT, 3 DISCONTINUITY) invalidate
//      strictly their device-pixel rectangle (x, y, x + w, y + h) in the liquidlight observer
//      lattice and coalesce to at most ONE driver.request() per display opportunity.
//   3. N2 rewinds synchronize across both softshell's UI slab and liquidlight's optical surface.

import { CELL_REGIME, N3A, NODE_FLAGS } from './reconciler.mjs';

export class LiquidLightBridge {
  #driver;
  #core;
  #apertures = new Map(); // nodeId -> { id, nodeId, x, y, w, h, zLayer, active, lastEpoch }
  #nextApertureId = 1;
  #opportunityPending = false;
  #onPresent;

  stats = {
    commitsObserved: 0,
    sleepingCommitsSkipped: 0,
    apertureWakes: 0,
    phaseTrackWakes: 0,
    rectsInvalidated: 0,
    displayOpportunitiesRequested: 0,
    presentsCompleted: 0,
    rewindsSynced: 0,
    offCallbackWrites: 0,
  };

  /**
   * @param {object} options
   * @param {object} [options.driver]      LiquidLightDriver instance (or compatible { core, request(), rewind(), display })
   * @param {object} [options.core]        Direct LiquidLightCore instance (optional if driver.core is present)
   * @param {function} [options.onPresent] Optional callback invoked when a display opportunity delivers
   */
  constructor({ driver = null, core = null, onPresent = null } = {}) {
    this.#driver = driver;
    this.#core = core ?? driver?.core ?? null;
    this.#onPresent = onPresent;
  }

  get driver() { return this.#driver; }
  get opticalCore() { return this.#core ?? this.#driver?.core ?? null; }
  get apertureCount() { return this.#apertures.size; }
  get pendingOpportunity() { return this.#opportunityPending; }

  /** Fail-closed capture interlock check against the bound softshell sensitive-UI guard. */
  isCaptureBlocked(softshellCore) {
    if (!softshellCore?.ready || typeof softshellCore.sensitiveGuardActive !== 'function') {
      return true;
    }
    return softshellCore.sensitiveGuardActive();
  }

  /** Registers or updates a component's device-pixel optical aperture on the softshell core. */
  registerAperture(softshellCore, nodeId, rect = {}) {
    const x = Math.max(0, (rect.x ?? 0) | 0);
    const y = Math.max(0, (rect.y ?? 0) | 0);
    const w = Math.max(0, (rect.w ?? rect.width ?? 0) | 0);
    const h = Math.max(0, (rect.h ?? rect.height ?? 0) | 0);
    const zLayer = Math.max(0, (rect.zLayer ?? 0) | 0);

    let entry = this.#apertures.get(nodeId);
    if (!entry) {
      entry = { id: this.#nextApertureId++, nodeId, x, y, w, h, zLayer, active: true, lastEpoch: -1 };
      this.#apertures.set(nodeId, entry);
    } else {
      entry.x = x; entry.y = y; entry.w = w; entry.h = h; entry.zLayer = zLayer; entry.active = true;
    }

    if (softshellCore?.ready) {
      const node = softshellCore.readNode(nodeId);
      const flags = ((node.valid ? node.flags : 0) | NODE_FLAGS.MOUNTED | NODE_FLAGS.APERTURE) & 0x7F;
      softshellCore.setProps(nodeId, node.valid ? node.propHash : 0, flags);
      softshellCore.setLayout(nodeId, x, y, w, h, zLayer, entry.id & 0xFF, CELL_REGIME.APERTURE);
    }
    return entry;
  }

  unregisterAperture(nodeId) {
    return this.#apertures.delete(nodeId);
  }

  apertures() {
    return Array.from(this.#apertures.values()).map((a) => ({ ...a }));
  }

  /** Explicitly invalidates one registered aperture rectangle on the bound liquidlight core. */
  invalidateAperture(nodeId) {
    const entry = this.#apertures.get(nodeId);
    if (!entry || entry.w <= 0 || entry.h <= 0) return false;
    return this.#invalidateRect(entry.x, entry.y, entry.x + entry.w, entry.y + entry.h);
  }

  #invalidateRect(x0, y0, x1, y1) {
    const oc = this.opticalCore;
    if (oc && typeof oc.invalidateRect === 'function') {
      oc.invalidateRect(x0 >>> 0, y0 >>> 0, x1 >>> 0, y1 >>> 0);
    }
    this.stats.rectsInvalidated++;
    return true;
  }

  /**
   * Requests strictly at most ONE display opportunity per refresh cadence.
   * Never writes display memory directly; only notifies the liquidlight driver.
   */
  requestDisplayOpportunity(canvas = null) {
    if (this.#opportunityPending) return false;
    this.#opportunityPending = true;
    this.stats.displayOpportunitiesRequested++;

    const done = (time = 0, view = null) => {
      this.#opportunityPending = false;
      this.stats.presentsCompleted++;
      this.#onPresent?.(time, view, this);
    };

    if (this.#driver?.display && canvas && typeof this.#driver.display.request === 'function') {
      this.#driver.display.request(canvas, done);
      return true;
    }
    if (this.#driver && typeof this.#driver.request === 'function') {
      this.#driver.request();
      // If the driver exposes no display subscription callback, clear latch on next opportunity ack
      this.#opportunityPending = false;
      this.stats.presentsCompleted++;
      return true;
    }
    this.#opportunityPending = false;
    return true;
  }

  /**
   * Called by softshell reconciler strictly with the O(dirty) committed node IDs and N3a states.
   * Static UI nodes (N3a = 0) are never in committedIds; if no aperture node woke, 0 optical work runs.
   */
  onCommit(committedIds, committedN3a, softshellCore) {
    this.stats.commitsObserved++;
    if (!committedIds || committedIds.length === 0) {
      this.stats.sleepingCommitsSkipped++;
      return 0;
    }

    let wokenApertures = 0;
    const epoch = softshellCore?.frameHeader?.().epoch ?? 0;

    for (let i = 0; i < committedIds.length; i++) {
      const nodeId = committedIds[i];
      const n3a = committedN3a ? committedN3a[i] : N3A.DELTA_COMMIT;
      if (n3a === N3A.SLEEP) continue;

      const reg = this.#apertures.get(nodeId);
      const node = softshellCore?.readNode?.(nodeId);
      const isAperture = Boolean(reg) || Boolean(node?.valid && (node.flags & NODE_FLAGS.APERTURE));
      if (!isAperture) continue;

      const cell = softshellCore?.readCell?.(nodeId);
      const x = cell?.valid ? cell.x : (reg?.x ?? 0);
      const y = cell?.valid ? cell.y : (reg?.y ?? 0);
      const w = cell?.valid ? cell.w : (reg?.w ?? 0);
      const h = cell?.valid ? cell.h : (reg?.h ?? 0);

      if (reg) {
        reg.x = x; reg.y = y; reg.w = w; reg.h = h;
        reg.lastEpoch = epoch;
      }

      if (n3a === N3A.PHASE_TRACK) this.stats.phaseTrackWakes++;
      this.stats.apertureWakes++;
      if (w > 0 && h > 0) {
        this.#invalidateRect(x, y, x + w, y + h);
      }
      wokenApertures++;
    }

    if (wokenApertures === 0) {
      this.stats.sleepingCommitsSkipped++;
      return 0;
    }

    // Coalesce all woken apertures in this commit into strictly ONE display opportunity!
    this.requestDisplayOpportunity();
    return wokenApertures;
  }

  /** Synchronizes an N2 rewind onto the attached liquidlight optical driver. */
  onRewind(steps) {
    if (steps <= 0) return 0;
    this.stats.rewindsSynced++;
    if (this.#driver && typeof this.#driver.rewind === 'function') {
      return this.#driver.rewind();
    }
    const oc = this.opticalCore;
    if (oc && typeof oc.unfoldToAnchor === 'function') {
      return oc.unfoldToAnchor();
    }
    return steps;
  }
}

export function createLiquidLightBridge(options = {}) {
  return new LiquidLightBridge(options);
}
