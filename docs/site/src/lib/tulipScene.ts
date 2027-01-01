import * as THREE from 'three';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';
import { EffectComposer } from 'three/examples/jsm/postprocessing/EffectComposer.js';
import { RenderPass } from 'three/examples/jsm/postprocessing/RenderPass.js';
import { UnrealBloomPass } from 'three/examples/jsm/postprocessing/UnrealBloomPass.js';

export type TulipMode = 'single-owner' | 'multi-owner';
export type ChaosMode = 'nominal' | 'harvest-stall' | 'bridge-storm';
export type CameraPreset = 'overview' | 'single-tulip' | 'xor-bridge';
export type ThemeMode = 'dark' | 'light';

export interface SelectedPetalInfo {
  poolId: number;
  slotId: number;
  stage: 'Feed' | 'Grain' | 'Harvest' | 'Stalled' | 'Bridge Leased';
  offsetHex: string;
  pageSizeKb: number;
  alignmentBytes: number;
  rmwCount: number;
}

export interface TulipSceneCallbacks {
  onSelectPetal?: (info: SelectedPetalInfo | null) => void;
  onWebGLFallback?: () => void;
}

const POOL_COUNT = 8;
const PETALS_PER_POOL = 3;
const TOTAL_PETALS = POOL_COUNT * PETALS_PER_POOL;
const BANK_PAGE_BYTES = 16384;

const CUBE_VERTICES: THREE.Vector3[] = [];
for (let i = 0; i < POOL_COUNT; i++) {
  const x = (i & 1 ? 1 : -1) * 1.45;
  const y = (i & 2 ? 1 : -1) * 1.45;
  const z = (i & 4 ? 1 : -1) * 1.45;
  CUBE_VERTICES.push(new THREE.Vector3(x, y, z));
}

const XOR_EDGES: Array<[number, number]> = [];
for (let i = 0; i < POOL_COUNT; i++) {
  for (let bit = 0; bit < 3; bit++) {
    const j = i ^ (1 << bit);
    if (i < j) XOR_EDGES.push([i, j]);
  }
}

const STAGE_COLORS = {
  feed: new THREE.Color('#62a8d6'),
  grain: new THREE.Color('#dfb33a'),
  harvest: new THREE.Color('#2ec486'),
  bridge: new THREE.Color('#818cf8'),
  chaos: new THREE.Color('#ea6262'),
};

const STAGE_LABELS: Array<SelectedPetalInfo['stage']> = ['Feed', 'Grain', 'Harvest'];

const CAMERA_PRESETS: Record<CameraPreset, { pos: THREE.Vector3; target: THREE.Vector3 }> = {
  overview: { pos: new THREE.Vector3(6.9, 4.3, 7.6), target: new THREE.Vector3(0, -0.15, 0) },
  'single-tulip': { pos: new THREE.Vector3(3.4, 2.5, 3.4), target: CUBE_VERTICES[7].clone().multiplyScalar(0.85) },
  'xor-bridge': { pos: new THREE.Vector3(0.4, 1.4, 5.8), target: new THREE.Vector3(0, 0.15, 1.2) },
};

export class TulipSceneController {
  private container: HTMLElement;
  private callbacks: TulipSceneCallbacks;
  private renderer!: THREE.WebGLRenderer;
  private composer: EffectComposer | null = null;
  private bloomPass: UnrealBloomPass | null = null;
  private scene!: THREE.Scene;
  private camera!: THREE.PerspectiveCamera;
  private controls!: OrbitControls;

  private rootGroup!: THREE.Group;
  private octaWire!: THREE.LineSegments;
  private petalBodyMesh!: THREE.InstancedMesh;
  private petalStripMesh!: THREE.InstancedMesh;
  private particleMesh!: THREE.InstancedMesh;
  private edgeMeshes: THREE.Mesh[] = [];
  private edgeMaterials: THREE.MeshBasicMaterial[] = [];
  private ghostRing!: THREE.LineLoop;

  private dummy = new THREE.Object3D();
  private tempColor = new THREE.Color();
  private tempVecA = new THREE.Vector3();
  private tempVecB = new THREE.Vector3();
  private tempQuat = new THREE.Quaternion();
  private pointer = new THREE.Vector2(-10, -10);
  private raycaster = new THREE.Raycaster();

  private mode: TulipMode = 'single-owner';
  private chaos: ChaosMode = 'nominal';
  private theme: ThemeMode = 'dark';
  private scrollProgress = 0;
  private hoveredInstance = -1;
  private selectedInstance = -1;

  private targetCamPos = CAMERA_PRESETS.overview.pos.clone();
  private targetLookAt = CAMERA_PRESETS.overview.target.clone();
  private camLerpActive = false;

  private rafId = 0;
  private disposed = false;
  private paused = false;
  private inViewport = true;
  private reducedMotion = false;
  private startTime = performance.now();
  private resizeObserver?: ResizeObserver;
  private intersectionObserver?: IntersectionObserver;

  constructor(container: HTMLElement, callbacks: TulipSceneCallbacks = {}) {
    this.container = container;
    this.callbacks = callbacks;
    this.reducedMotion = window.matchMedia?.('(prefers-reduced-motion: reduce)').matches ?? false;
    this.init();
  }

  private init(): void {
    const width = Math.max(this.container.clientWidth, 320);
    const height = Math.max(this.container.clientHeight, 320);

    try {
      this.renderer = new THREE.WebGLRenderer({
        antialias: true,
        alpha: true,
        powerPreference: 'high-performance',
      });
    } catch {
      this.callbacks.onWebGLFallback?.();
      return;
    }

    const dpr = Math.min(window.devicePixelRatio || 1, width < 640 ? 1.5 : 2);
    this.renderer.setPixelRatio(dpr);
    this.renderer.setSize(width, height);
    this.renderer.toneMapping = THREE.ACESFilmicToneMapping;
    this.renderer.toneMappingExposure = 1.05;
    this.renderer.domElement.setAttribute('role', 'img');
    this.renderer.domElement.setAttribute(
      'aria-label',
      'Interactive 3D Q3 Octahedral Tulip memory graph with 8 pools, 12 XOR edges, and 24 cache-line-isolated 16 KB petals. Drag to rotate, scroll to zoom.'
    );
    this.renderer.domElement.style.display = 'block';
    this.renderer.domElement.style.width = '100%';
    this.renderer.domElement.style.height = '100%';
    this.container.appendChild(this.renderer.domElement);

    this.scene = new THREE.Scene();
    this.scene.background = new THREE.Color('#0b0e12');

    // Procedural RoomEnvironment IBL (0 KB external HDR fetch)
    const pmrem = new THREE.PMREMGenerator(this.renderer);
    const envTex = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
    this.scene.environment = envTex;
    this.scene.environmentIntensity = 0.65;
    pmrem.dispose();

    this.camera = new THREE.PerspectiveCamera(38, width / height, 0.1, 80);
    this.camera.position.copy(CAMERA_PRESETS.overview.pos);

    this.controls = new OrbitControls(this.camera, this.renderer.domElement);
    this.controls.enableDamping = true;
    this.controls.dampingFactor = 0.06;
    this.controls.enablePan = false;
    this.controls.minDistance = 2.8;
    this.controls.maxDistance = 14;
    this.controls.addEventListener('start', () => {
      this.camLerpActive = false;
    });

    // 3-point calm aerospace lighting
    const keyLight = new THREE.DirectionalLight('#e6ebf1', 1.8);
    keyLight.position.set(6, 8, 7);
    this.scene.add(keyLight);

    const rimLight = new THREE.DirectionalLight('#62a8d6', 0.85);
    rimLight.position.set(-7, 3, -6);
    this.scene.add(rimLight);

    const fillLight = new THREE.HemisphereLight('#1e293b', '#0b0e12', 0.4);
    this.scene.add(fillLight);

    this.rootGroup = new THREE.Group();
    this.scene.add(this.rootGroup);

    this.buildGeometry();

    // Selective bloom only on high-emissive 64B strips & signal capsules (desktop only)
    if (width >= 640 && !this.reducedMotion) {
      this.composer = new EffectComposer(this.renderer);
      this.composer.addPass(new RenderPass(this.scene, this.camera));
      this.bloomPass = new UnrealBloomPass(new THREE.Vector2(width, height), 0.26, 0.35, 0.92);
      this.composer.addPass(this.bloomPass);
    }

    this.bindEvents();
    this.updateFrame(0);
    if (!this.reducedMotion) {
      this.animate();
    }
  }

  private buildGeometry(): void {
    // 1. Inner dual octahedron wireframe
    const octaGeo = new THREE.OctahedronGeometry(1.02, 0);
    const octaEdges = new THREE.EdgesGeometry(octaGeo);
    const octaMat = new THREE.LineBasicMaterial({
      color: '#62a8d6',
      transparent: true,
      opacity: 0.24,
    });
    this.octaWire = new THREE.LineSegments(octaEdges, octaMat);
    this.rootGroup.add(this.octaWire);
    octaGeo.dispose();

    // 2. 12 Q3 XOR hypercube edges
    const cylGeo = new THREE.CylinderGeometry(0.016, 0.016, 1, 8, 1);
    const up = new THREE.Vector3(0, 1, 0);
    for (const [a, b] of XOR_EDGES) {
      const pA = CUBE_VERTICES[a];
      const pB = CUBE_VERTICES[b];
      const mat = new THREE.MeshBasicMaterial({
        color: '#62a8d6',
        transparent: true,
        opacity: 0.22,
      });
      const mesh = new THREE.Mesh(cylGeo, mat);
      const mid = new THREE.Vector3().addVectors(pA, pB).multiplyScalar(0.5);
      const dir = new THREE.Vector3().subVectors(pB, pA);
      const len = dir.length();
      mesh.position.copy(mid);
      mesh.scale.set(1, len, 1);
      mesh.quaternion.setFromUnitVectors(up, dir.normalize());
      this.rootGroup.add(mesh);
      this.edgeMeshes.push(mesh);
      this.edgeMaterials.push(mat);
    }

    // 3. 24 cache-line-isolated 16 KB petal bodies (1 InstancedMesh)
    const petalGeo = new THREE.BoxGeometry(0.46, 0.085, 0.34);
    const petalMat = new THREE.MeshStandardMaterial({
      color: '#1b222c',
      metalness: 0.85,
      roughness: 0.34,
    });
    this.petalBodyMesh = new THREE.InstancedMesh(petalGeo, petalMat, TOTAL_PETALS);
    this.petalBodyMesh.instanceMatrix.setUsage(THREE.DynamicDrawUsage);
    this.rootGroup.add(this.petalBodyMesh);

    // 4. 24 emissive 64B cache-line strips (1 InstancedMesh)
    const stripGeo = new THREE.BoxGeometry(0.47, 0.022, 0.055);
    const stripMat = new THREE.MeshBasicMaterial({
      color: '#ffffff',
      toneMapped: false,
    });
    this.petalStripMesh = new THREE.InstancedMesh(stripGeo, stripMat, TOTAL_PETALS);
    this.petalStripMesh.instanceMatrix.setUsage(THREE.DynamicDrawUsage);
    this.rootGroup.add(this.petalStripMesh);

    // 5. 96 signal capsules flowing Feed -> Grain -> Harvest (1 InstancedMesh)
    const capGeo = new THREE.SphereGeometry(0.042, 10, 10);
    const capMat = new THREE.MeshBasicMaterial({
      color: '#ffffff',
      toneMapped: false,
    });
    this.particleMesh = new THREE.InstancedMesh(capGeo, capMat, 96);
    this.particleMesh.instanceMatrix.setUsage(THREE.DynamicDrawUsage);
    this.rootGroup.add(this.particleMesh);

    // 6. Ghost Baseline reference ring
    const ringPts: THREE.Vector3[] = [];
    const segs = 72;
    for (let i = 0; i < segs; i++) {
      const ang = (i / segs) * Math.PI * 2;
      ringPts.push(new THREE.Vector3(Math.cos(ang) * 2.95, 0, Math.sin(ang) * 2.95));
    }
    const ringGeo = new THREE.BufferGeometry().setFromPoints(ringPts);
    const ringMat = new THREE.LineBasicMaterial({
      color: '#d9964f',
      transparent: true,
      opacity: 0.25,
    });
    this.ghostRing = new THREE.LineLoop(ringGeo, ringMat);
    this.rootGroup.add(this.ghostRing);
  }

  private getPoolCenter(poolId: number, explode: number): THREE.Vector3 {
    const base = CUBE_VERTICES[poolId];
    return this.tempVecA.copy(base).multiplyScalar(1 + explode * 0.28);
  }

  private getPetalInfo(instanceId: number): SelectedPetalInfo {
    const poolId = Math.floor(instanceId / PETALS_PER_POOL);
    const slotId = instanceId % PETALS_PER_POOL;
    const isStalled = this.chaos === 'harvest-stall' && poolId === 3;
    const isBridge = this.chaos === 'bridge-storm' && (poolId % 2 === 0 || this.mode === 'multi-owner');
    const stage: SelectedPetalInfo['stage'] = isStalled
      ? 'Stalled'
      : isBridge && this.chaos === 'bridge-storm'
        ? 'Bridge Leased'
        : STAGE_LABELS[slotId];
    const byteOffset = instanceId * BANK_PAGE_BYTES;
    return {
      poolId,
      slotId,
      stage,
      offsetHex: '0x' + byteOffset.toString(16).toUpperCase().padStart(6, '0'),
      pageSizeKb: 16,
      alignmentBytes: 64,
      rmwCount: this.mode === 'single-owner' ? 0 : 7,
    };
  }

  private updateFrame(elapsedSec: number): void {
    const explode = THREE.MathUtils.clamp((this.scrollProgress - 0.08) / 0.22, 0, 1);
    const flatten = THREE.MathUtils.clamp((this.scrollProgress - 0.34) / 0.2, 0, 1);
    const settle = THREE.MathUtils.clamp((this.scrollProgress - 0.58) / 0.2, 0, 1);

    const rotSpeed = this.reducedMotion ? 0 : 0.14 * (1 - settle * 0.65);
    if (!this.reducedMotion) {
      this.rootGroup.rotation.y = elapsedSec * rotSpeed + this.scrollProgress * 0.9;
      this.octaWire.rotation.y = -elapsedSec * 0.18;
      this.octaWire.rotation.x = Math.sin(elapsedSec * 0.3) * 0.1;
    }

    const chaosJitterAmp = this.chaos === 'nominal' ? 0 : this.chaos === 'harvest-stall' ? 0.045 : 0.07;

    // Update 24 petals + 64B emissive strips
    for (let p = 0; p < POOL_COUNT; p++) {
      const center = this.getPoolCenter(p, explode);
      const baseX = center.x;
      const baseY = THREE.MathUtils.lerp(center.y, ((p % 2) - 0.5) * 0.55, flatten * 0.65);
      const baseZ = center.z;

      for (let s = 0; s < PETALS_PER_POOL; s++) {
        const idx = p * PETALS_PER_POOL + s;
        const phase = (elapsedSec * (this.mode === 'single-owner' ? 1.1 : 0.72) + p * 0.35 + s * 0.333) % 1;
        const ang = (s / PETALS_PER_POOL) * Math.PI * 2 + elapsedSec * (this.reducedMotion ? 0 : 0.35);
        const radius = 0.36 + explode * 0.24;

        let jitterX = 0;
        let jitterY = 0;
        const isStalledPool = this.chaos === 'harvest-stall' && p === 3;
        if (chaosJitterAmp > 0 && (isStalledPool || this.chaos === 'bridge-storm')) {
          jitterX = Math.sin(elapsedSec * 28 + idx * 3.1) * chaosJitterAmp;
          jitterY = Math.cos(elapsedSec * 23 + idx * 1.7) * chaosJitterAmp * 0.6;
        }

        const px = baseX + Math.cos(ang) * radius + jitterX;
        const py = baseY + (s - 1) * (0.14 + explode * 0.16) + jitterY;
        const pz = baseZ + Math.sin(ang) * radius;

        const isHighlighted = idx === this.hoveredInstance || idx === this.selectedInstance;
        const scale = isHighlighted ? 1.18 : 1.0;

        this.dummy.position.set(px, py, pz);
        this.dummy.rotation.set(0, -ang + Math.PI / 2, 0);
        this.dummy.scale.setScalar(scale);
        this.dummy.updateMatrix();
        this.petalBodyMesh.setMatrixAt(idx, this.dummy.matrix);

        // 64B strip on outer edge
        this.dummy.position.set(px, py + 0.052 * scale, pz);
        this.dummy.scale.set(scale, scale, scale);
        this.dummy.updateMatrix();
        this.petalStripMesh.setMatrixAt(idx, this.dummy.matrix);

        // Emissive state color
        if (isStalledPool) {
          this.tempColor.copy(STAGE_COLORS.chaos);
        } else if (this.chaos === 'bridge-storm' && p % 2 === 0) {
          this.tempColor.copy(STAGE_COLORS.bridge).lerp(STAGE_COLORS.chaos, 0.45);
        } else if (s === 0) {
          this.tempColor.copy(STAGE_COLORS.feed);
        } else if (s === 1) {
          this.tempColor.copy(STAGE_COLORS.grain);
        } else {
          this.tempColor.copy(STAGE_COLORS.harvest);
        }

        const pulse = isHighlighted ? 1.85 : 0.95 + Math.sin(phase * Math.PI * 2) * 0.35;
        this.tempColor.multiplyScalar(pulse);
        this.petalStripMesh.setColorAt(idx, this.tempColor);
      }
    }
    this.petalBodyMesh.instanceMatrix.needsUpdate = true;
    this.petalStripMesh.instanceMatrix.needsUpdate = true;
    if (this.petalStripMesh.instanceColor) this.petalStripMesh.instanceColor.needsUpdate = true;

    // Update 96 signal capsules flowing Feed -> Grain -> Harvest (and XOR bridges)
    for (let i = 0; i < 96; i++) {
      const isEdgePulse = i >= 72;
      if (!isEdgePulse) {
        const poolId = i % POOL_COUNT;
        const lane = Math.floor(i / POOL_COUNT) % 3;
        const center = this.getPoolCenter(poolId, explode);
        const speed = this.chaos === 'harvest-stall' && poolId === 3 ? 0.05 : this.mode === 'single-owner' ? 1.35 : 0.95;
        const t = (elapsedSec * speed * 0.45 + lane * 0.333 + poolId * 0.13) % 1;
        const ang = t * Math.PI * 2;
        const r = 0.42 + explode * 0.24;
        const py = THREE.MathUtils.lerp(center.y, ((poolId % 2) - 0.5) * 0.55, flatten * 0.65);

        this.dummy.position.set(center.x + Math.cos(ang) * r, py + Math.sin(ang * 2) * 0.1, center.z + Math.sin(ang) * r);
        this.dummy.rotation.set(0, 0, 0);
        this.dummy.scale.setScalar(0.8 + Math.sin(t * Math.PI) * 0.45);
        this.dummy.updateMatrix();
        this.particleMesh.setMatrixAt(i, this.dummy.matrix);

        if (this.chaos === 'harvest-stall' && poolId === 3) {
          this.tempColor.copy(STAGE_COLORS.chaos);
        } else if (t < 0.33) {
          this.tempColor.copy(STAGE_COLORS.feed);
        } else if (t < 0.66) {
          this.tempColor.copy(STAGE_COLORS.grain);
        } else {
          this.tempColor.copy(STAGE_COLORS.harvest);
        }
        this.particleMesh.setColorAt(i, this.tempColor.multiplyScalar(1.3));
      } else {
        const eIdx = (i - 72) % XOR_EDGES.length;
        const [a, b] = XOR_EDGES[eIdx];
        const active = this.mode === 'multi-owner' || this.chaos === 'bridge-storm';
        if (!active) {
          this.dummy.position.set(0, -100, 0);
          this.dummy.scale.setScalar(0.001);
        } else {
          const t = (elapsedSec * (this.chaos === 'bridge-storm' ? 1.8 : 0.75) + eIdx * 0.17) % 1;
          const pA = this.tempVecA.copy(CUBE_VERTICES[a]).multiplyScalar(1 + explode * 0.28);
          const pB = this.tempVecB.copy(CUBE_VERTICES[b]).multiplyScalar(1 + explode * 0.28);
          this.dummy.position.lerpVectors(pA, pB, t);
          this.dummy.scale.setScalar(this.chaos === 'bridge-storm' ? 1.3 : 0.95);
          this.tempColor.copy(this.chaos === 'bridge-storm' ? STAGE_COLORS.chaos : STAGE_COLORS.bridge);
          this.particleMesh.setColorAt(i, this.tempColor.multiplyScalar(1.4));
        }
        this.dummy.updateMatrix();
        this.particleMesh.setMatrixAt(i, this.dummy.matrix);
      }
    }
    this.particleMesh.instanceMatrix.needsUpdate = true;
    if (this.particleMesh.instanceColor) this.particleMesh.instanceColor.needsUpdate = true;

    // Update XOR edge cylinders opacity/color
    const up = this.tempVecB.set(0, 1, 0);
    for (let i = 0; i < XOR_EDGES.length; i++) {
      const [a, b] = XOR_EDGES[i];
      const pA = CUBE_VERTICES[a];
      const pB = CUBE_VERTICES[b];
      const scale = 1 + explode * 0.28;
      this.tempVecA.copy(pA).add(pB).multiplyScalar(0.5 * scale);
      const mesh = this.edgeMeshes[i];
      mesh.position.copy(this.tempVecA);
      const dist = pA.distanceTo(pB) * scale;
      mesh.scale.set(1, dist, 1);
      this.tempQuat.setFromUnitVectors(up, this.tempVecA.copy(pB).sub(pA).normalize());
      mesh.quaternion.copy(this.tempQuat);

      const mat = this.edgeMaterials[i];
      if (this.chaos === 'bridge-storm') {
        mat.color.copy(STAGE_COLORS.chaos);
        mat.opacity = 0.55 + Math.sin(elapsedSec * 12 + i) * 0.25;
      } else if (this.mode === 'multi-owner') {
        mat.color.copy(STAGE_COLORS.bridge);
        mat.opacity = 0.45;
      } else {
        mat.color.set(this.theme === 'dark' ? '#62a8d6' : '#0f5c8e');
        mat.opacity = this.theme === 'dark' ? 0.16 : 0.26;
      }
    }

    // Ghost Baseline ring subtly drifts when chaos is injected
    const ringMat = this.ghostRing.material as THREE.LineBasicMaterial;
    ringMat.opacity = this.chaos === 'nominal' ? 0.2 : 0.48;
    this.ghostRing.scale.setScalar(1 + Math.sin(elapsedSec * 1.4) * (this.chaos === 'nominal' ? 0.01 : 0.055));

    // Smooth camera preset transition
    if (this.camLerpActive) {
      this.camera.position.lerp(this.targetCamPos, 0.08);
      this.controls.target.lerp(this.targetLookAt, 0.08);
      if (this.camera.position.distanceTo(this.targetCamPos) < 0.02) {
        this.camLerpActive = false;
      }
    }

    this.controls.update();
    if (this.composer && this.theme === 'dark') {
      this.composer.render();
    } else {
      this.renderer.render(this.scene, this.camera);
    }
  }

  private animate = (): void => {
    if (this.disposed) return;
    this.rafId = requestAnimationFrame(this.animate);
    if (this.paused || !this.inViewport) return;
    const elapsedSec = (performance.now() - this.startTime) * 0.001;
    this.updateFrame(elapsedSec);
  };

  private bindEvents(): void {
    const dom = this.renderer.domElement;

    const updatePointer = (clientX: number, clientY: number) => {
      const rect = dom.getBoundingClientRect();
      this.pointer.x = ((clientX - rect.left) / rect.width) * 2 - 1;
      this.pointer.y = -((clientY - rect.top) / rect.height) * 2 + 1;
    };

    const pick = (emitSelect: boolean) => {
      this.raycaster.setFromCamera(this.pointer, this.camera);
      const hits = this.raycaster.intersectObject(this.petalBodyMesh, false);
      if (hits.length > 0 && hits[0].instanceId !== undefined) {
        this.hoveredInstance = hits[0].instanceId;
        dom.style.cursor = 'pointer';
        if (emitSelect) {
          this.selectedInstance = hits[0].instanceId;
          this.callbacks.onSelectPetal?.(this.getPetalInfo(hits[0].instanceId));
        }
      } else {
        this.hoveredInstance = -1;
        dom.style.cursor = 'grab';
        if (emitSelect) {
          this.selectedInstance = -1;
          this.callbacks.onSelectPetal?.(null);
        }
      }
    };

    dom.addEventListener('pointermove', (ev) => {
      updatePointer(ev.clientX, ev.clientY);
      pick(false);
    });
    dom.addEventListener('pointerdown', (ev) => {
      updatePointer(ev.clientX, ev.clientY);
      pick(true);
    });
    dom.addEventListener(
      'touchstart',
      (ev) => {
        if (ev.touches.length > 0) {
          updatePointer(ev.touches[0].clientX, ev.touches[0].clientY);
          pick(true);
        }
      },
      { passive: true }
    );

    const onVisibility = () => {
      this.paused = document.hidden;
    };
    document.addEventListener('visibilitychange', onVisibility);

    this.resizeObserver = new ResizeObserver(() => {
      if (this.disposed) return;
      const w = Math.max(this.container.clientWidth, 320);
      const h = Math.max(this.container.clientHeight, 320);
      this.camera.aspect = w / h;
      this.camera.updateProjectionMatrix();
      this.renderer.setSize(w, h);
      this.composer?.setSize(w, h);
    });
    this.resizeObserver.observe(this.container);

    this.intersectionObserver = new IntersectionObserver(
      (entries) => {
        this.inViewport = entries.some((e) => e.isIntersecting);
      },
      { threshold: 0.05 }
    );
    this.intersectionObserver.observe(this.container);
  }

  public setMode(mode: TulipMode): void {
    this.mode = mode;
    if (this.selectedInstance >= 0) {
      this.callbacks.onSelectPetal?.(this.getPetalInfo(this.selectedInstance));
    }
    if (this.reducedMotion) this.updateFrame(0);
  }

  public setChaos(chaos: ChaosMode): void {
    this.chaos = chaos;
    if (this.selectedInstance >= 0) {
      this.callbacks.onSelectPetal?.(this.getPetalInfo(this.selectedInstance));
    }
    if (this.reducedMotion) this.updateFrame(0);
  }

  public setTheme(theme: ThemeMode): void {
    this.theme = theme;
    if (this.scene) {
      this.scene.background = new THREE.Color(theme === 'dark' ? '#0b0e12' : '#f7f8fa');
    }
    const petalMat = this.petalBodyMesh?.material as THREE.MeshStandardMaterial | undefined;
    if (petalMat) {
      petalMat.color.set(theme === 'dark' ? '#1b222c' : '#334155');
    }
    if (this.reducedMotion) this.updateFrame(0);
  }

  public setScrollProgress(p: number): void {
    this.scrollProgress = THREE.MathUtils.clamp(p, 0, 1);
    if (this.reducedMotion) this.updateFrame(0);
  }

  public setCameraPreset(preset: CameraPreset): void {
    const cfg = CAMERA_PRESETS[preset];
    this.targetCamPos.copy(cfg.pos);
    this.targetLookAt.copy(cfg.target);
    this.camLerpActive = true;
    if (this.reducedMotion) {
      this.camera.position.copy(cfg.pos);
      this.controls.target.copy(cfg.target);
      this.updateFrame(0);
    }
  }

  public dispose(): void {
    this.disposed = true;
    cancelAnimationFrame(this.rafId);
    this.resizeObserver?.disconnect();
    this.intersectionObserver?.disconnect();
    this.controls?.dispose();
    this.composer?.dispose();
    this.renderer?.dispose();
    if (this.renderer?.domElement?.parentNode === this.container) {
      this.container.removeChild(this.renderer.domElement);
    }
  }
}
