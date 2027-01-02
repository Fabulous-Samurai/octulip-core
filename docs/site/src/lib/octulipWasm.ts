// Zero-copy TypeScript bridge to freestanding C++26 octulip_core.wasm (SIMD128)

export interface OctulipWasmSnapshot {
  ready: boolean;
  binaryBytes: number;
  telemetryPtr: number;
  telemetrySize: number;
  totalSwaps: number;
  totalQ3Hops: number;
  rmwInstructions: number;
  activePetals: number;
  chaosLevel: number;
  lastBatchIters: number;
  checksumAcc: number;
  nsPerSwap: number;
  mSwapsPerSec: number;
  petalStates: Uint32Array;
  poolHeat: Float32Array;
  waveform: Float32Array;
  waveCursor: number;
}

interface OctulipWasmExports {
  memory: WebAssembly.Memory;
  octulip_init: () => void;
  octulip_step: (iterations: number, chaosLevel: number, q3Enabled: number) => number;
  octulip_get_telemetry_ptr: () => number;
  octulip_get_telemetry_size: () => number;
  octulip_get_wave_cursor: () => number;
  octulip_q3_neighbor: (poolId: number, edgeIndex: number) => number;
}

const POOL_COUNT = 8;
const TOTAL_PETALS = 24;
const WAVE_SAMPLES = 64;

export class OctulipWasmEngine {
  private exports: OctulipWasmExports | null = null;
  private telemetryPtr = 0;
  private telemetrySize = 0;
  private binaryBytes = 0;
  private ready = false;
  private loading: Promise<boolean> | null = null;

  // Zero-copy views directly into WASM linear memory
  private headerU32: Uint32Array | null = null;
  private petalStatesView: Uint32Array = new Uint32Array(TOTAL_PETALS);
  private poolHeatView: Float32Array = new Float32Array(POOL_COUNT);
  private waveformView: Float32Array = new Float32Array(WAVE_SAMPLES);
  private cachedBuffer: ArrayBufferLike | null = null;

  // Interactive runtime controls (shared between 3D world and Live Kernel Lab)
  public batchIterations = 4000;
  public chaosLevel = 0;
  public q3Enabled = true;

  private lastNsPerSwap = 22.7;
  private lastMSwapsPerSec = 44.0;

  public async init(): Promise<boolean> {
    if (this.ready) return true;
    if (this.loading) return this.loading;

    this.loading = (async () => {
      try {
        const base = (import.meta.env.BASE_URL || '/').replace(/\/$/, '');
        const url = `${base}/wasm/octulip_core.wasm`;
        const resp = await fetch(url);
        if (!resp.ok) return false;
        const bytes = await resp.arrayBuffer();
        this.binaryBytes = bytes.byteLength;

        const { instance } = await WebAssembly.instantiate(bytes, {});
        const exp = instance.exports as unknown as OctulipWasmExports;
        if (!exp.memory || typeof exp.octulip_init !== 'function') return false;

        this.exports = exp;
        exp.octulip_init();
        this.telemetryPtr = exp.octulip_get_telemetry_ptr();
        this.telemetrySize = exp.octulip_get_telemetry_size();
        this.bindViews();
        // Warm up 1 initial batch
        this.step(2048, 0, true);
        this.ready = true;
        return true;
      } catch {
        return false;
      }
    })();

    return this.loading;
  }

  private bindViews(): void {
    if (!this.exports) return;
    const buf = this.exports.memory.buffer;
    if (this.cachedBuffer === buf && this.headerU32) return;
    this.cachedBuffer = buf;

    const base = this.telemetryPtr;
    // TelemetryBlock layout:
    // 0..31:   8 x uint32_t header fields (32 bytes)
    // 32..127: 24 x uint32_t petal_states (96 bytes)
    // 128..159: 8 x float pool_heat (32 bytes)
    // 160..415: 64 x float waveform (256 bytes)
    this.headerU32 = new Uint32Array(buf, base, 8);
    this.petalStatesView = new Uint32Array(buf, base + 32, TOTAL_PETALS);
    this.poolHeatView = new Float32Array(buf, base + 128, POOL_COUNT);
    this.waveformView = new Float32Array(buf, base + 160, WAVE_SAMPLES);
  }

  public step(iterations = this.batchIterations, chaos = this.chaosLevel, q3 = this.q3Enabled): OctulipWasmSnapshot {
    if (this.exports) {
      const t0 = performance.now();
      const swaps = this.exports.octulip_step(iterations | 0, chaos | 0, q3 ? 1 : 0);
      const dtMs = Math.max(performance.now() - t0, 0.002);
      this.bindViews();

      if (swaps > 0) {
        const ns = (dtMs * 1_000_000) / swaps;
        this.lastNsPerSwap = this.lastNsPerSwap * 0.78 + ns * 0.22;
        this.lastMSwapsPerSec = (swaps / dtMs) / 1000;
      }
    }
    return this.getSnapshot();
  }

  public burst(iterations = 250_000): OctulipWasmSnapshot {
    return this.step(iterations, Math.max(this.chaosLevel, 65), true);
  }

  public isReady(): boolean {
    return this.ready;
  }

  public getSnapshot(): OctulipWasmSnapshot {
    if (!this.ready || !this.exports || !this.headerU32) {
      return {
        ready: false,
        binaryBytes: this.binaryBytes,
        telemetryPtr: 0,
        telemetrySize: 0,
        totalSwaps: 0,
        totalQ3Hops: 0,
        rmwInstructions: 0,
        activePetals: 0,
        chaosLevel: this.chaosLevel,
        lastBatchIters: this.batchIterations,
        checksumAcc: 0,
        nsPerSwap: 22.7,
        mSwapsPerSec: 0,
        petalStates: this.petalStatesView,
        poolHeat: this.poolHeatView,
        waveform: this.waveformView,
        waveCursor: 0,
      };
    }

    const h = this.headerU32;
    const totalSwaps = h[0] + h[1] * 4294967296;
    return {
      ready: true,
      binaryBytes: this.binaryBytes,
      telemetryPtr: this.telemetryPtr,
      telemetrySize: this.telemetrySize,
      totalSwaps,
      totalQ3Hops: h[2],
      rmwInstructions: h[3],
      activePetals: h[4],
      chaosLevel: h[5],
      lastBatchIters: h[6],
      checksumAcc: h[7],
      nsPerSwap: this.lastNsPerSwap,
      mSwapsPerSec: this.lastMSwapsPerSec,
      petalStates: this.petalStatesView,
      poolHeat: this.poolHeatView,
      waveform: this.waveformView,
      waveCursor: this.exports.octulip_get_wave_cursor(),
    };
  }
}

let singleton: OctulipWasmEngine | null = null;

export function getOctulipWasm(): OctulipWasmEngine {
  if (!singleton) {
    singleton = new OctulipWasmEngine();
  }
  return singleton;
}
