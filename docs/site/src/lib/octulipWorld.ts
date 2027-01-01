import * as THREE from 'three';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';
import { EffectComposer } from 'three/examples/jsm/postprocessing/EffectComposer.js';
import { RenderPass } from 'three/examples/jsm/postprocessing/RenderPass.js';
import { UnrealBloomPass } from 'three/examples/jsm/postprocessing/UnrealBloomPass.js';

export type WorldMode = 'tulip' | 'q3' | 'shm' | 'chaos' | 'proof';

export interface OctulipWorldCallbacks {
  onWebGLFallback?: () => void;
  onActChange?: (actIndex: number) => void;
}

const POOL_COUNT = 8;
const PETALS_PER_POOL = 3;
const TOTAL_PETALS = POOL_COUNT * PETALS_PER_POOL;

const MODE_TELEMETRY: Record<
  WorldMode,
  { value: string; unit: string; line1: string; line2: string; accent: string; sub: string }
> = {
  tulip: {
    value: '22.7',
    unit: 'ns',
    line1: '16 KiB PETALSWAP p50',
    line2: '0-RMW · SPSC TULIP',
    accent: '#D4FF3F',
    sub: 'p99.9 29.1 ns',
  },
  q3: {
    value: 'Q3',
    unit: 'Δ=3',
    line1: '8 POOLS · 12 XOR EDGES',
    line2: 'MULTI-OWNER CAS SWAP',
    accent: '#62B6FF',
    sub: '≤9 CAS PROBES',
  },
  shm: {
    value: '321',
    unit: 'ns',
    line1: 'SHM ZERO-COPY IPC p50',
    line2: '3.9× vs ICEORYX2',
    accent: '#2EE89A',
    sub: '0 ALLOCATIONS',
  },
  chaos: {
    value: '400',
    unit: 'ns',
    line1: 'CORE-2 HIL UNDER CHURN',
    line2: '2.98× TIGHTER p99',
    accent: '#FF3B4E',
    sub: 'FAULT ISOLATED',
  },
  proof: {
    value: '68',
    unit: 'thm',
    line1: 'LEAN 4 OPEN-CORE PROOFS',
    line2: '7 TLA+ · GENMC RC11',
    accent: '#D4FF3F',
    sub: '0 SORRY / AXIOM',
  },
};

const TERRAIN_VERT = /* glsl */ `
  uniform float uTime;
  uniform float uChaos;
  uniform float uFlatten;
  varying float vHeight;
  varying float vDist;
  varying vec2 vUv;

  float hash(vec2 p) {
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123);
  }

  float noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash(i);
    float b = hash(i + vec2(1.0, 0.0));
    float c = hash(i + vec2(0.0, 1.0));
    float d = hash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
  }

  float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    for (int i = 0; i < 4; i++) {
      v += a * noise(p);
      p *= 2.04;
      a *= 0.5;
    }
    return v;
  }

  void main() {
    vUv = uv;
    vec3 pos = position;
    float dist = length(pos.xz);
    vDist = dist;

    // Flat deterministic valley under the instrument, rising latency ridges outward
    float valley = smoothstep(3.2, 13.5, dist);
    float n1 = fbm(pos.xz * 0.14 + vec2(uTime * 0.015, -uTime * 0.01));
    float n2 = fbm(pos.xz * 0.28 - vec2(0.0, uTime * (0.02 + uChaos * 0.08)));
    float ridge = pow(max(n1 * 0.72 + n2 * 0.28, 0.0), 1.45);
    float h = ridge * (3.8 + uChaos * 4.4) * valley * (1.0 - uFlatten);

    pos.y += h - 1.35;
    vHeight = h;
    gl_Position = projectionMatrix * modelViewMatrix * vec4(pos, 1.0);
  }
`;

const TERRAIN_FRAG = /* glsl */ `
  uniform float uTime;
  uniform float uChaos;
  uniform float uIvory;
  uniform vec3 uBgColor;
  uniform vec3 uAccent;
  varying float vHeight;
  varying float vDist;

  void main() {
    // Crisp glowing topographic elevation contour lines
    float lineCoord = vHeight * 2.75;
    float contour = abs(fract(lineCoord) - 0.5);
    float line = 1.0 - smoothstep(0.0, 0.065, contour);
    float majorLine = 1.0 - smoothstep(0.0, 0.08, abs(fract(vHeight * 0.68) - 0.5));

    // Expanding radar pulse ring
    float pulseDist = fract(vDist * 0.065 - uTime * (0.14 + uChaos * 0.22));
    float pulse = smoothstep(0.92, 0.995, pulseDist) * smoothstep(2.6, 8.0, vDist);

    // Subtle polar under-glow under the titanium instrument
    float underGlow = exp(-vDist * vDist * 0.075);

    vec3 darkBase = vec3(0.025, 0.032, 0.045);
    vec3 ivoryBase = vec3(0.94, 0.92, 0.89);
    vec3 baseCol = mix(darkBase, ivoryBase, uIvory);

    vec3 contourCol = mix(vec3(0.28, 0.34, 0.42), vec3(0.15, 0.19, 0.24), uIvory);
    vec3 scanCol = mix(uAccent, vec3(1.0, 0.23, 0.31), uChaos);

    vec3 col = baseCol;
    col = mix(col, contourCol, line * (0.34 + 0.14 * (1.0 - uIvory)));
    col = mix(col, scanCol, majorLine * 0.32 * smoothstep(1.2, 5.5, vDist));
    col += scanCol * pulse * 0.95 * (1.0 - uIvory * 0.65);
    col += mix(vec3(0.12, 0.45, 0.58), vec3(0.18, 0.88, 0.58), uChaos * 0.0 + 0.5) * underGlow * (0.28 * (1.0 - uIvory));

    // Smooth radial distance fog to background void
    float fog = smoothstep(14.0, 38.0, vDist);
    col = mix(col, uBgColor, fog);

    gl_FragColor = vec4(col, 1.0 - fog * 0.92);
  }
`;

const PARTICLE_VERT = /* glsl */ `
  uniform float uTime;
  uniform float uIvory;
  attribute float aScale;
  varying float vAlpha;

  void main() {
    vec3 p = position;
    p.y += sin(uTime * 0.35 + position.x * 0.5) * 0.35;
    vec4 mv = modelViewMatrix * vec4(p, 1.0);
    gl_Position = projectionMatrix * mv;
    gl_PointSize = aScale * (180.0 / max(-mv.z, 1.5));
    vAlpha = mix(0.52, 0.32, uIvory) * smoothstep(32.0, 6.0, -mv.z);
  }
`;

const PARTICLE_FRAG = /* glsl */ `
  uniform vec3 uColor;
  varying float vAlpha;

  void main() {
    float d = length(gl_PointCoord - vec2(0.5));
    if (d > 0.5) discard;
    float soft = 1.0 - smoothstep(0.12, 0.5, d);
    gl_FragColor = vec4(uColor, soft * vAlpha);
  }
`;

export class OctulipWorldController {
  private container: HTMLElement;
  private callbacks: OctulipWorldCallbacks;
  private renderer!: THREE.WebGLRenderer;
  private composer: EffectComposer | null = null;
  private bloomPass: UnrealBloomPass | null = null;
  private scene!: THREE.Scene;
  private camera!: THREE.PerspectiveCamera;

  private terrainMat!: THREE.ShaderMaterial;
  private particleMat!: THREE.ShaderMaterial;
  private instrumentGroup!: THREE.Group;
  private petalPivot!: THREE.Group;
  private petalMeshes: THREE.Mesh[] = [];
  private petalMats: THREE.MeshStandardMaterial[] = [];
  private petalEdgeMats: THREE.MeshBasicMaterial[] = [];
  private flowTubes: THREE.Mesh[] = [];
  private reticleGroup!: THREE.Group;
  private reticleInner!: THREE.Group;
  private reticleOuter!: THREE.Group;
  private ghostRing!: THREE.LineLoop;

  private dialCanvas!: HTMLCanvasElement;
  private dialCtx!: CanvasRenderingContext2D;
  private dialTexture!: THREE.CanvasTexture;

  private bgObsidian = new THREE.Color('#06080b');
  private bgIvory = new THREE.Color('#f3efe7');
  private currentBg = new THREE.Color('#06080b');
  private tmpColor = new THREE.Color();

  private targetScroll = 0;
  private smoothScroll = 0;
  private pointerX = 0;
  private pointerY = 0;
  private smoothPointerX = 0;
  private smoothPointerY = 0;

  private mode: WorldMode = 'tulip';
  private chaosTarget = 0;
  private chaosSmooth = 0;
  private currentAct = 0;
  private lastDialDraw = 0;

  private rafId = 0;
  private disposed = false;
  private paused = false;
  private reducedMotion = false;
  private startTime = performance.now();
  private resizeObserver?: ResizeObserver;

  constructor(container: HTMLElement, callbacks: OctulipWorldCallbacks = {}) {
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
    this.renderer.toneMappingExposure = 1.1;
    this.renderer.domElement.setAttribute('aria-hidden', 'true');
    this.renderer.domElement.style.display = 'block';
    this.renderer.domElement.style.width = '100%';
    this.renderer.domElement.style.height = '100%';
    this.container.appendChild(this.renderer.domElement);

    this.scene = new THREE.Scene();
    this.scene.background = this.bgObsidian.clone();

    // Procedural studio IBL (0 KB network)
    const pmrem = new THREE.PMREMGenerator(this.renderer);
    const env = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
    this.scene.environment = env;
    this.scene.environmentIntensity = 0.85;
    pmrem.dispose();

    this.camera = new THREE.PerspectiveCamera(40, width / height, 0.1, 140);
    this.camera.position.set(0.2, 3.1, 7.8);

    // Dramatic aerospace lighting
    const key = new THREE.DirectionalLight('#f5f7fa', 2.2);
    key.position.set(6, 10, 7);
    this.scene.add(key);

    const rim = new THREE.DirectionalLight('#7dd3fc', 1.15);
    rim.position.set(-8, 4, -6);
    this.scene.add(rim);

    const warmRim = new THREE.DirectionalLight('#d4ff3f', 0.45);
    warmRim.position.set(5, -2, -5);
    this.scene.add(warmRim);

    const hemi = new THREE.HemisphereLight('#334155', '#06080b', 0.45);
    this.scene.add(hemi);

    this.buildTerrain();
    this.buildInstrument();
    this.buildPetalsAndTubes();
    this.buildRadarReticle();
    this.buildParticles();

    if (width >= 640 && !this.reducedMotion) {
      this.composer = new EffectComposer(this.renderer);
      this.composer.addPass(new RenderPass(this.scene, this.camera));
      this.bloomPass = new UnrealBloomPass(new THREE.Vector2(width, height), 0.34, 0.45, 0.88);
      this.composer.addPass(this.bloomPass);
    }

    this.bindEvents();
    this.drawDial(0);
    this.renderFrame(0);
    if (!this.reducedMotion) {
      this.animate();
    }
  }

  private buildTerrain(): void {
    const geo = new THREE.PlaneGeometry(88, 88, 150, 150);
    geo.rotateX(-Math.PI / 2);

    this.terrainMat = new THREE.ShaderMaterial({
      vertexShader: TERRAIN_VERT,
      fragmentShader: TERRAIN_FRAG,
      transparent: true,
      uniforms: {
        uTime: { value: 0 },
        uChaos: { value: 0 },
        uFlatten: { value: 0 },
        uIvory: { value: 0 },
        uBgColor: { value: this.bgObsidian.clone() },
        uAccent: { value: new THREE.Color('#d4ff3f') },
      },
    });
    const terrain = new THREE.Mesh(geo, this.terrainMat);
    this.scene.add(terrain);
  }

  private buildInstrument(): void {
    this.instrumentGroup = new THREE.Group();
    this.scene.add(this.instrumentGroup);

    // Sculpted brushed titanium chassis (Polaris DNA)
    const profile = [
      new THREE.Vector2(0.0, -0.34),
      new THREE.Vector2(1.92, -0.34),
      new THREE.Vector2(2.12, -0.18),
      new THREE.Vector2(2.18, 0.08),
      new THREE.Vector2(2.08, 0.24),
      new THREE.Vector2(1.88, 0.26),
      new THREE.Vector2(1.82, 0.12),
      new THREE.Vector2(0.0, 0.12),
    ];
    const bodyGeo = new THREE.LatheGeometry(profile, 72);
    const bodyMat = new THREE.MeshStandardMaterial({
      color: '#252b36',
      metalness: 0.92,
      roughness: 0.24,
    });
    const body = new THREE.Mesh(bodyGeo, bodyMat);
    this.instrumentGroup.add(body);

    // Outer precision chamfer ring
    const bezelGeo = new THREE.TorusGeometry(2.05, 0.048, 20, 96);
    bezelGeo.rotateX(Math.PI / 2);
    const bezelMat = new THREE.MeshStandardMaterial({
      color: '#525e70',
      metalness: 0.96,
      roughness: 0.16,
    });
    const bezel = new THREE.Mesh(bezelGeo, bezelMat);
    bezel.position.y = 0.21;
    this.instrumentGroup.add(bezel);

    // 60 knurled teeth around outer chassis (1 InstancedMesh)
    const toothGeo = new THREE.BoxGeometry(0.04, 0.16, 0.06);
    const toothMat = new THREE.MeshStandardMaterial({
      color: '#394352',
      metalness: 0.9,
      roughness: 0.28,
    });
    const teeth = new THREE.InstancedMesh(toothGeo, toothMat, 60);
    const d = new THREE.Object3D();
    for (let i = 0; i < 60; i++) {
      const a = (i / 60) * Math.PI * 2;
      d.position.set(Math.cos(a) * 2.18, -0.02, Math.sin(a) * 2.18);
      d.rotation.set(0, -a, 0);
      d.updateMatrix();
      teeth.setMatrixAt(i, d.matrix);
    }
    this.instrumentGroup.add(teeth);

    // Side tactile crown button
    const crownGeo = new THREE.CylinderGeometry(0.16, 0.16, 0.26, 24);
    crownGeo.rotateZ(Math.PI / 2);
    const crown = new THREE.Mesh(crownGeo, bezelMat);
    crown.position.set(2.22, 0.02, 0);
    this.instrumentGroup.add(crown);

    // Live 1024×1024 CanvasTexture OLED dial
    this.dialCanvas = document.createElement('canvas');
    this.dialCanvas.width = 1024;
    this.dialCanvas.height = 1024;
    this.dialCtx = this.dialCanvas.getContext('2d')!;
    this.dialTexture = new THREE.CanvasTexture(this.dialCanvas);
    this.dialTexture.colorSpace = THREE.SRGBColorSpace;
    this.dialTexture.anisotropy = 4;

    const dialGeo = new THREE.CircleGeometry(1.83, 72);
    dialGeo.rotateX(-Math.PI / 2);
    const dialMat = new THREE.MeshBasicMaterial({ map: this.dialTexture });
    const dial = new THREE.Mesh(dialGeo, dialMat);
    dial.position.y = 0.135;
    this.instrumentGroup.add(dial);

    // Curved reflective sapphire dome (safe glossy glass, zero black-screen transmission risk)
    const glassGeo = new THREE.SphereGeometry(2.65, 64, 32, 0, Math.PI * 2, 0, 0.72);
    const glassMat = new THREE.MeshPhysicalMaterial({
      color: '#d8e8f8',
      transparent: true,
      opacity: 0.06,
      roughness: 0.16,
      metalness: 0.04,
      clearcoat: 0.35,
      clearcoatRoughness: 0.18,
      reflectivity: 0.65,
      depthWrite: false,
    });
    const glass = new THREE.Mesh(glassGeo, glassMat);
    glass.position.y = -1.94;
    this.instrumentGroup.add(glass);
  }

  private buildPetalsAndTubes(): void {
    this.petalPivot = new THREE.Group();
    this.instrumentGroup.add(this.petalPivot);

    // Extruded beveled titanium blade shape representing each 16 KiB petal
    const shape = new THREE.Shape();
    shape.moveTo(-0.18, -0.05);
    shape.lineTo(0.18, -0.05);
    shape.lineTo(0.24, 0.56);
    shape.lineTo(0.0, 0.72);
    shape.lineTo(-0.24, 0.56);
    shape.closePath();

    const petalGeo = new THREE.ExtrudeGeometry(shape, {
      depth: 0.05,
      bevelEnabled: true,
      bevelThickness: 0.015,
      bevelSize: 0.015,
      bevelSegments: 2,
    });
    petalGeo.rotateX(-Math.PI / 2);

    const edgeGeo = new THREE.BoxGeometry(0.32, 0.018, 0.045);

    const stageColors = ['#62b6ff', '#f5b73b', '#2ee89a'];

    for (let i = 0; i < TOTAL_PETALS; i++) {
      const slot = i % PETALS_PER_POOL;
      const mat = new THREE.MeshStandardMaterial({
        color: '#1c2430',
        metalness: 0.88,
        roughness: 0.28,
      });
      const mesh = new THREE.Mesh(petalGeo, mat);
      const eMat = new THREE.MeshBasicMaterial({
        color: stageColors[slot],
        toneMapped: false,
      });
      const edge = new THREE.Mesh(edgeGeo, eMat);
      edge.position.set(0, 0.072, -0.54);
      mesh.add(edge);

      this.petalPivot.add(mesh);
      this.petalMeshes.push(mesh);
      this.petalMats.push(mat);
      this.petalEdgeMats.push(eMat);
    }

    // 8 curved Bezier data-flow conduits from outer petals to core
    for (let p = 0; p < POOL_COUNT; p++) {
      const ang = (p / POOL_COUNT) * Math.PI * 2;
      const curve = new THREE.CatmullRomCurve3([
        new THREE.Vector3(Math.cos(ang) * 0.4, 0.14, Math.sin(ang) * 0.4),
        new THREE.Vector3(Math.cos(ang) * 1.6, 0.35, Math.sin(ang) * 1.6),
        new THREE.Vector3(Math.cos(ang) * 2.55, 0.08, Math.sin(ang) * 2.55),
      ]);
      const tGeo = new THREE.TubeGeometry(curve, 24, 0.014, 6, false);
      const tMat = new THREE.MeshBasicMaterial({
        color: p % 2 === 0 ? '#d4ff3f' : '#2ee89a',
        transparent: true,
        opacity: 0.0,
        toneMapped: false,
      });
      const tube = new THREE.Mesh(tGeo, tMat);
      this.petalPivot.add(tube);
      this.flowTubes.push(tube);
    }
  }

  private buildRadarReticle(): void {
    this.reticleGroup = new THREE.Group();
    this.reticleGroup.position.y = 0.05;
    this.scene.add(this.reticleGroup);

    this.reticleInner = new THREE.Group();
    this.reticleOuter = new THREE.Group();
    this.reticleGroup.add(this.reticleInner, this.reticleOuter);

    // Inner segmented arc ticks (72 ticks, 1 InstancedMesh)
    const tickGeo = new THREE.BoxGeometry(0.025, 0.01, 0.18);
    const tickMat = new THREE.MeshBasicMaterial({
      color: '#d4ff3f',
      transparent: true,
      opacity: 0.65,
    });
    const ticks = new THREE.InstancedMesh(tickGeo, tickMat, 72);
    const d = new THREE.Object3D();
    for (let i = 0; i < 72; i++) {
      const a = (i / 72) * Math.PI * 2;
      const len = i % 6 === 0 ? 1.8 : 0.85;
      d.position.set(Math.cos(a) * 3.15, 0, Math.sin(a) * 3.15);
      d.rotation.set(0, -a + Math.PI / 2, 0);
      d.scale.set(1, 1, len);
      d.updateMatrix();
      ticks.setMatrixAt(i, d.matrix);
    }
    this.reticleInner.add(ticks);

    // Outer calibrated radar arcs
    const arcGeo = new THREE.RingGeometry(3.52, 3.56, 64, 1, 0, Math.PI * 0.42);
    arcGeo.rotateX(-Math.PI / 2);
    const arcMat = new THREE.MeshBasicMaterial({
      color: '#d4ff3f',
      side: THREE.DoubleSide,
      transparent: true,
      opacity: 0.72,
    });
    for (let k = 0; k < 3; k++) {
      const arc = new THREE.Mesh(arcGeo, arcMat);
      arc.rotation.y = (k * Math.PI * 2) / 3;
      this.reticleOuter.add(arc);
    }

    // 4 cardinal '+' crosshairs
    const barGeo = new THREE.BoxGeometry(0.24, 0.01, 0.026);
    const crossMat = new THREE.MeshBasicMaterial({ color: '#f5f7fa', transparent: true, opacity: 0.55 });
    for (let k = 0; k < 4; k++) {
      const a = (k / 4) * Math.PI * 2 + Math.PI / 4;
      const g = new THREE.Group();
      const b1 = new THREE.Mesh(barGeo, crossMat);
      const b2 = new THREE.Mesh(barGeo, crossMat);
      b2.rotation.y = Math.PI / 2;
      g.add(b1, b2);
      g.position.set(Math.cos(a) * 4.15, 0, Math.sin(a) * 4.15);
      this.reticleOuter.add(g);
    }

    // Ghost Baseline outer ring
    const pts: THREE.Vector3[] = [];
    for (let i = 0; i < 96; i++) {
      const a = (i / 96) * Math.PI * 2;
      pts.push(new THREE.Vector3(Math.cos(a) * 4.55, 0, Math.sin(a) * 4.55));
    }
    this.ghostRing = new THREE.LineLoop(
      new THREE.BufferGeometry().setFromPoints(pts),
      new THREE.LineBasicMaterial({ color: '#f5a524', transparent: true, opacity: 0.3 })
    );
    this.reticleGroup.add(this.ghostRing);
  }

  private buildParticles(): void {
    const count = 1400;
    const pos = new Float32Array(count * 3);
    const scales = new Float32Array(count);
    for (let i = 0; i < count; i++) {
      const r = 3.5 + Math.random() * 28;
      const a = Math.random() * Math.PI * 2;
      pos[i * 3] = Math.cos(a) * r;
      pos[i * 3 + 1] = (Math.random() - 0.35) * 14;
      pos[i * 3 + 2] = Math.sin(a) * r;
      scales[i] = 0.25 + Math.random() * 0.7;
    }
    const geo = new THREE.BufferGeometry();
    geo.setAttribute('position', new THREE.BufferAttribute(pos, 3));
    geo.setAttribute('aScale', new THREE.BufferAttribute(scales, 1));
    this.particleMat = new THREE.ShaderMaterial({
      vertexShader: PARTICLE_VERT,
      fragmentShader: PARTICLE_FRAG,
      transparent: true,
      depthWrite: false,
      uniforms: {
        uTime: { value: 0 },
        uIvory: { value: 0 },
        uColor: { value: new THREE.Color('#2ee89a') },
      },
    });
    this.scene.add(new THREE.Points(geo, this.particleMat));
  }

  private drawDial(elapsedSec: number): void {
    const ctx = this.dialCtx;
    const c = 512;
    const info = MODE_TELEMETRY[this.mode];

    ctx.clearRect(0, 0, 1024, 1024);

    // Deep radial OLED background
    const grad = ctx.createRadialGradient(c, c - 40, 40, c, c, 512);
    grad.addColorStop(0, this.mode === 'chaos' ? '#2c0d13' : '#0f272e');
    grad.addColorStop(0.62, '#070a0f');
    grad.addColorStop(1, '#030407');
    ctx.fillStyle = grad;
    ctx.fillRect(0, 0, 1024, 1024);

    // Degree tick ring
    for (let i = 0; i < 120; i++) {
      const a = (i / 120) * Math.PI * 2 - Math.PI / 2;
      const major = i % 15 === 0;
      const r0 = major ? 448 : 464;
      const r1 = 486;
      ctx.strokeStyle = major ? 'rgba(245,247,250,0.62)' : 'rgba(245,247,250,0.18)';
      ctx.lineWidth = major ? 4 : 2;
      ctx.beginPath();
      ctx.moveTo(c + Math.cos(a) * r0, c + Math.sin(a) * r0);
      ctx.lineTo(c + Math.cos(a) * r1, c + Math.sin(a) * r1);
      ctx.stroke();
    }

    // 24-petal live status ring
    const colors = ['#62b6ff', '#f5b73b', '#2ee89a'];
    for (let i = 0; i < TOTAL_PETALS; i++) {
      const a0 = (i / TOTAL_PETALS) * Math.PI * 2 + elapsedSec * (this.mode === 'chaos' ? 0.55 : 0.22);
      const a1 = a0 + (Math.PI * 2) / TOTAL_PETALS - 0.04;
      ctx.strokeStyle = this.mode === 'chaos' && i % 4 === 0 ? '#ff3b4e' : colors[i % 3];
      ctx.lineWidth = 14;
      ctx.beginPath();
      ctx.arc(c, c, 405, a0, a1);
      ctx.stroke();
    }

    // Subtle wireframe rings
    ctx.strokeStyle = 'rgba(245,247,250,0.10)';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(c, c, 320, 0, Math.PI * 2);
    ctx.stroke();

    // Live oscilloscope waveform
    ctx.strokeStyle = info.accent;
    ctx.lineWidth = 4;
    ctx.beginPath();
    for (let x = 220; x <= 804; x += 6) {
      const t = (x - 220) / 584;
      const env = Math.sin(t * Math.PI);
      const amp = this.mode === 'chaos' ? 44 : 18;
      const wave =
        Math.sin(t * 24 + elapsedSec * 5.2) * amp * env +
        Math.cos(t * 41 - elapsedSec * 3.1) * (amp * 0.35) * env;
      const y = 685 + wave;
      if (x === 220) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.stroke();

    // Center typography
    ctx.textAlign = 'center';
    ctx.fillStyle = 'rgba(245,247,250,0.6)';
    ctx.font = '600 24px "IBM Plex Mono", monospace';
    ctx.fillText(info.line1, c, 310);

    ctx.fillStyle = '#f5f7fa';
    ctx.font = '700 184px "Space Grotesk", sans-serif';
    ctx.fillText(info.value, c, 495);

    ctx.fillStyle = info.accent;
    ctx.font = '600 44px "IBM Plex Mono", monospace';
    ctx.fillText(info.unit, c, 558);

    ctx.fillStyle = 'rgba(245,247,250,0.78)';
    ctx.font = '500 26px "IBM Plex Mono", monospace';
    ctx.fillText(info.line2, c, 790);

    ctx.fillStyle = info.accent;
    ctx.font = '600 24px "IBM Plex Mono", monospace';
    ctx.fillText(info.sub, c, 834);

    // Cardinal pool markers
    ctx.fillStyle = 'rgba(245,247,250,0.46)';
    ctx.font = '600 24px "IBM Plex Mono", monospace';
    ctx.fillText('P0', c, 210);
    ctx.fillText('P4', c, 888);
    ctx.fillText('P2', 890, c + 8);
    ctx.fillText('P6', 134, c + 8);

    this.dialTexture.needsUpdate = true;
  }

  private renderFrame(elapsedSec: number): void {
    this.smoothScroll += (this.targetScroll - this.smoothScroll) * 0.085;
    this.smoothPointerX += (this.pointerX - this.smoothPointerX) * 0.06;
    this.smoothPointerY += (this.pointerY - this.smoothPointerY) * 0.06;

    const targetChaos = this.mode === 'chaos' || (this.smoothScroll > 0.56 && this.smoothScroll < 0.74) ? 1 : 0;
    this.chaosSmooth += (targetChaos - this.chaosSmooth) * 0.06;

    const s = this.smoothScroll;

    // 6-Act polarity (Act 3 = warm Polaris ivory #F3EFE7)
    const act = s < 0.17 ? 0 : s < 0.35 ? 1 : s < 0.55 ? 2 : s < 0.73 ? 3 : s < 0.89 ? 4 : 5;
    if (act !== this.currentAct) {
      this.currentAct = act;
      this.callbacks.onActChange?.(act);
    }

    const ivoryBlend =
      THREE.MathUtils.smoothstep(s, 0.32, 0.40) * (1 - THREE.MathUtils.smoothstep(s, 0.51, 0.59));

    this.currentBg.copy(this.bgObsidian).lerp(this.bgIvory, ivoryBlend);
    this.scene.background = this.currentBg;

    // Camera choreography spline (3/4 heroic -> top-down nadir -> ivory side-top -> storm -> proof monolith -> orbit)
    const camStops: Array<[number, number, number, number]> = [
      [0.0, 0.2, 2.9, 8.2],
      [0.24, 0.0, 8.8, 1.35],
      [0.44, 4.4, 4.8, 5.2],
      [0.64, -1.8, 3.2, 7.6],
      [0.82, 0.0, 6.2, 5.2],
      [1.0, -3.2, 2.8, 8.6],
    ];
    let camX = 0.2,
      camY = 2.9,
      camZ = 8.2;
    for (let i = 0; i < camStops.length - 1; i++) {
      const a = camStops[i];
      const b = camStops[i + 1];
      if (s >= a[0] && s <= b[0]) {
        const t = THREE.MathUtils.smoothstep(s, a[0], b[0]);
        camX = THREE.MathUtils.lerp(a[1], b[1], t);
        camY = THREE.MathUtils.lerp(a[2], b[2], t);
        camZ = THREE.MathUtils.lerp(a[3], b[3], t);
        break;
      }
    }

    this.camera.position.set(
      camX + this.smoothPointerX * 0.55,
      camY - this.smoothPointerY * 0.35,
      camZ
    );
    this.camera.lookAt(0, THREE.MathUtils.lerp(-0.15, 0.1, ivoryBlend), 0);

    // Exploded CAD petal expansion in Act 2 / Q3 mode
    const explodeScroll =
      THREE.MathUtils.smoothstep(s, 0.14, 0.25) * (1 - THREE.MathUtils.smoothstep(s, 0.72, 0.86));
    const explode = this.mode === 'q3' ? Math.max(explodeScroll, 0.88) : explodeScroll;

    for (let i = 0; i < TOTAL_PETALS; i++) {
      const pool = Math.floor(i / PETALS_PER_POOL);
      const slot = i % PETALS_PER_POOL;
      const baseAng = (pool / POOL_COUNT) * Math.PI * 2 + elapsedSec * (this.mode === 'proof' ? 0 : 0.14);
      const ang = baseAng + (slot - 1) * 0.19;
      const radius = 1.65 + explode * (0.95 + slot * 0.22);
      const yOff = 0.08 + explode * (slot - 1) * 0.24;

      const mesh = this.petalMeshes[i];
      mesh.position.set(Math.cos(ang) * radius, yOff, Math.sin(ang) * radius);
      mesh.rotation.set(0, -ang + Math.PI / 2, explode * (slot - 1) * 0.08);
      mesh.scale.setScalar(0.6 + explode * 0.48);

      const eMat = this.petalEdgeMats[i];
      if (this.chaosSmooth > 0.3 && pool % 3 === 0) {
        eMat.color.set('#ff3b4e');
      } else {
        eMat.color.set(slot === 0 ? '#62b6ff' : slot === 1 ? '#f5b73b' : '#2ee89a');
      }
    }

    for (const tube of this.flowTubes) {
      const mat = tube.material as THREE.MeshBasicMaterial;
      mat.opacity = explode * (0.28 + 0.2 * Math.sin(elapsedSec * 4));
      mat.color.set(this.chaosSmooth > 0.3 ? '#ff3b4e' : '#d4ff3f');
    }

    // Instrument subtle hover breathing
    this.instrumentGroup.position.y = Math.sin(elapsedSec * 1.1) * 0.06;
    this.instrumentGroup.rotation.y = this.smoothPointerX * 0.08;
    this.instrumentGroup.rotation.x = this.smoothPointerY * 0.05;

    // Radar reticle visibility (bright in Act 2 nadir & Q3/SHM modes)
    const reticleAlpha =
      0.16 +
      THREE.MathUtils.smoothstep(s, 0.15, 0.26) * (1 - THREE.MathUtils.smoothstep(s, 0.56, 0.7)) * 0.72 +
      (this.mode === 'q3' || this.mode === 'shm' ? 0.35 : 0);
    this.reticleInner.rotation.y = elapsedSec * (this.mode === 'proof' ? 0 : 0.12);
    this.reticleOuter.rotation.y = -elapsedSec * (this.mode === 'proof' ? 0 : 0.08);
    this.reticleGroup.scale.setScalar(0.95 + explode * 0.12);
    (this.ghostRing.material as THREE.LineBasicMaterial).opacity =
      0.22 + this.chaosSmooth * 0.45 + reticleAlpha * 0.1;

    // Terrain shader uniforms
    this.terrainMat.uniforms.uTime.value = elapsedSec;
    this.terrainMat.uniforms.uChaos.value = this.chaosSmooth;
    this.terrainMat.uniforms.uFlatten.value = ivoryBlend * 0.85 + (this.mode === 'proof' ? 0.65 : 0);
    this.terrainMat.uniforms.uIvory.value = ivoryBlend;
    this.terrainMat.uniforms.uBgColor.value.copy(this.currentBg);
    this.terrainMat.uniforms.uAccent.value.copy(
      this.tmpColor.set(this.mode === 'shm' ? '#2ee89a' : '#d4ff3f')
    );

    // Particle field polarity
    this.particleMat.uniforms.uTime.value = elapsedSec;
    this.particleMat.uniforms.uIvory.value = ivoryBlend;
    this.particleMat.uniforms.uColor.value.copy(
      this.tmpColor.set(this.chaosSmooth > 0.4 ? '#ff3b4e' : '#2ee89a').lerp(new THREE.Color('#27303f'), ivoryBlend)
    );

    // Throttle OLED CanvasTexture redraw (~18 fps for crispness & low CPU)
    if (elapsedSec - this.lastDialDraw > 0.055) {
      this.lastDialDraw = elapsedSec;
      this.drawDial(elapsedSec);
    }

    if (this.composer && ivoryBlend < 0.35) {
      this.composer.render();
    } else {
      this.renderer.render(this.scene, this.camera);
    }
  }

  private animate = (): void => {
    if (this.disposed) return;
    this.rafId = requestAnimationFrame(this.animate);
    if (this.paused) return;
    this.renderFrame((performance.now() - this.startTime) * 0.001);
  };

  private bindEvents(): void {
    const onPointer = (ev: PointerEvent) => {
      this.pointerX = (ev.clientX / Math.max(window.innerWidth, 1)) * 2 - 1;
      this.pointerY = (ev.clientY / Math.max(window.innerHeight, 1)) * 2 - 1;
    };
    window.addEventListener('pointermove', onPointer, { passive: true });

    const onVis = () => {
      this.paused = document.hidden;
    };
    document.addEventListener('visibilitychange', onVis);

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
  }

  public setScrollProgress(p: number): void {
    this.targetScroll = THREE.MathUtils.clamp(p, 0, 1);
    if (this.reducedMotion) this.renderFrame(0);
  }

  public setMode(mode: WorldMode): void {
    this.mode = mode;
    this.chaosTarget = mode === 'chaos' ? 1 : 0;
    this.drawDial((performance.now() - this.startTime) * 0.001);
    if (this.reducedMotion) this.renderFrame(0);
  }

  public dispose(): void {
    this.disposed = true;
    cancelAnimationFrame(this.rafId);
    this.resizeObserver?.disconnect();
    this.composer?.dispose();
    this.renderer?.dispose();
    this.dialTexture?.dispose();
    if (this.renderer?.domElement?.parentNode === this.container) {
      this.container.removeChild(this.renderer.domElement);
    }
  }
}
