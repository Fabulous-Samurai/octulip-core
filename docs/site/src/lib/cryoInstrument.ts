import * as THREE from 'three';
import { GLTFLoader } from 'three/examples/jsm/loaders/GLTFLoader.js';
import { EffectComposer } from 'three/examples/jsm/postprocessing/EffectComposer.js';
import { RenderPass } from 'three/examples/jsm/postprocessing/RenderPass.js';
import { UnrealBloomPass } from 'three/examples/jsm/postprocessing/UnrealBloomPass.js';
import { OutputPass } from 'three/examples/jsm/postprocessing/OutputPass.js';
import { getOctulipWasm, type OctulipWasmSnapshot } from './octulipWasm';

export type QualityTier = 'ULTRA' | 'HIGH' | 'ECO' | 'NO_WEBGL';
export type InstrumentMode = 'single' | 'multi';
export type StationId = 'overview' | 'benchmarks' | 'rc11' | 'kernel' | 'proofs';

export interface HoveredPetalInfo {
  poolId: number;
  petalIndex: number;
  localIdx: number;
  stateLabel: 'IDLE' | 'FEED' | 'GRAIN' | 'HARVEST';
  screenX: number;
  screenY: number;
}

export interface CryoTelemetryReadout {
  tier: QualityTier;
  modelLoaded: boolean;
  envSource: 'hdr-webp' | 'procedural';
  wasmReady: boolean;
  binaryBytes: number;
  totalSwaps: number;
  totalQ3Hops: number;
  nsPerSwap: number;
  rmwInstructions: number;
  activePetals: number;
}

export interface CryoInstrumentOptions {
  container: HTMLElement;
  onReadout?: (data: CryoTelemetryReadout) => void;
  onHoverPetal?: (info: HoveredPetalInfo | null) => void;
  onClickPetal?: (poolId: number, petalIndex: number) => void;
  onContextLost?: () => void;
}

export interface CryoInstrumentHandle {
  setMode: (mode: InstrumentMode) => void;
  setStation: (station: StationId, panelOpen: boolean) => void;
  setExploded: (exploded: boolean) => void;
  setPaused: (paused: boolean) => void;
  resetView: () => void;
  triggerPulse: (kind: 'rc11-broken' | 'rc11-fixed' | 'wasm-burst') => void;
  getTier: () => QualityTier;
  dispose: () => void;
}

const STATE_LABELS: Array<'IDLE' | 'FEED' | 'GRAIN' | 'HARVEST'> = ['IDLE', 'FEED', 'GRAIN', 'HARVEST'];

function detectQualityTier(): QualityTier {
  if (typeof window === 'undefined') return 'NO_WEBGL';
  const testCanvas = document.createElement('canvas');
  const gl = testCanvas.getContext('webgl2');
  if (!gl) return 'NO_WEBGL';

  const cores = navigator.hardwareConcurrency || 4;
  const isMobile = window.matchMedia('(max-width: 767px)').matches;
  const reduced = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  if (reduced) return 'ECO';
  if (isMobile || cores <= 4) return 'HIGH';
  return 'ULTRA';
}

function damp(cur: number, target: number, lambda: number, dt: number): number {
  const clamped = Math.min(Math.max(dt, 0), 0.064);
  return cur + (target - cur) * (1 - Math.exp(-lambda * clamped));
}

function createBrushedMetalMaps(): { roughnessMap: THREE.CanvasTexture; bumpMap: THREE.CanvasTexture } {
  const size = 256;
  const rCanvas = document.createElement('canvas');
  rCanvas.width = size;
  rCanvas.height = size;
  const rCtx = rCanvas.getContext('2d')!;

  const bCanvas = document.createElement('canvas');
  bCanvas.width = size;
  bCanvas.height = size;
  const bCtx = bCanvas.getContext('2d')!;

  let seed = 0x51a7c3f1;
  const nextRand = () => {
    seed = (seed * 1664525 + 1013904223) >>> 0;
    return seed / 4294967296;
  };

  rCtx.fillStyle = 'rgb(82,82,82)';
  rCtx.fillRect(0, 0, size, size);
  bCtx.fillStyle = 'rgb(128,128,128)';
  bCtx.fillRect(0, 0, size, size);

  for (let y = 0; y < size; y++) {
    const shadeR = Math.round(62 + nextRand() * 48);
    const shadeB = Math.round(108 + nextRand() * 40);
    rCtx.fillStyle = `rgb(${shadeR},${shadeR},${shadeR})`;
    rCtx.fillRect(0, y, size, 1);
    bCtx.fillStyle = `rgb(${shadeB},${shadeB},${shadeB})`;
    bCtx.fillRect(0, y, size, 1);

    const microX = Math.floor(nextRand() * size);
    const microW = 24 + Math.floor(nextRand() * 96);
    const grooveR = Math.round(56 + nextRand() * 58);
    rCtx.fillStyle = `rgba(${grooveR},${grooveR},${grooveR},0.55)`;
    rCtx.fillRect(microX, y, microW, 1);
  }

  const roughnessMap = new THREE.CanvasTexture(rCanvas);
  roughnessMap.wrapS = THREE.RepeatWrapping;
  roughnessMap.wrapT = THREE.RepeatWrapping;
  roughnessMap.repeat.set(2, 2);
  roughnessMap.colorSpace = THREE.NoColorSpace;

  const bumpMap = new THREE.CanvasTexture(bCanvas);
  bumpMap.wrapS = THREE.RepeatWrapping;
  bumpMap.wrapT = THREE.RepeatWrapping;
  bumpMap.repeat.set(2, 2);
  bumpMap.colorSpace = THREE.NoColorSpace;

  return { roughnessMap, bumpMap };
}

function createContactShadowTexture(): THREE.CanvasTexture {
  const size = 256;
  const canvas = document.createElement('canvas');
  canvas.width = size;
  canvas.height = size;
  const ctx = canvas.getContext('2d')!;
  const grad = ctx.createRadialGradient(size / 2, size / 2, size * 0.08, size / 2, size / 2, size * 0.5);
  grad.addColorStop(0, 'rgba(0, 0, 0, 0.78)');
  grad.addColorStop(0.55, 'rgba(0, 47, 167, 0.22)');
  grad.addColorStop(1, 'rgba(0, 0, 0, 0)');
  ctx.fillStyle = grad;
  ctx.fillRect(0, 0, size, size);
  const tex = new THREE.CanvasTexture(canvas);
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

function createProceduralStudioEnv(renderer: THREE.WebGLRenderer): THREE.WebGLRenderTarget {
  const envScene = new THREE.Scene();
  envScene.background = new THREE.Color('#0d1016');
  const panelGeo = new THREE.PlaneGeometry(1, 1);

  const addPanel = (
    color: string,
    intensity: number,
    pos: [number, number, number],
    lookAt: [number, number, number],
    scale: [number, number, number],
  ) => {
    const mat = new THREE.MeshBasicMaterial({
      color: new THREE.Color(color).multiplyScalar(intensity),
      side: THREE.DoubleSide,
    });
    const mesh = new THREE.Mesh(panelGeo, mat);
    mesh.position.set(...pos);
    mesh.scale.set(...scale);
    mesh.lookAt(...lookAt);
    envScene.add(mesh);
  };

  addPanel('#f4f2ee', 3.6, [4.2, 4.4, 4.8], [0, 0, 0], [5.8, 3.2, 1]);
  addPanel('#dce6ff', 5.6, [6.5, 7.2, -8.8], [0, 0, 0], [8.5, 1.5, 1]);
  addPanel('#002FA7', 5.0, [-5.2, 1.0, 3.6], [0, 0, 0], [5.4, 3.8, 1]);
  addPanel('#7FA3FF', 2.4, [-4.8, 3.8, -5.0], [0, 0, 0], [4.5, 2.4, 1]);
  addPanel('#1b2230', 1.2, [0, -4.5, 0], [0, 0, 0], [10, 10, 1]);

  const pmrem = new THREE.PMREMGenerator(renderer);
  pmrem.compileEquirectangularShader();
  const rt = pmrem.fromScene(envScene, 0.035);
  envScene.traverse((obj) => {
    if (obj instanceof THREE.Mesh) {
      obj.geometry.dispose();
      if (obj.material instanceof THREE.Material) obj.material.dispose();
    }
  });
  pmrem.dispose();
  return rt;
}

interface StationCameraPose {
  dist: number;
  offsetX: number; // Shifts model left/right in screen space when side panel is docked
  offsetY: number;
  euler: [number, number, number];
}

function getStationPose(station: StationId, panelOpen: boolean, isDesktop: boolean): StationCameraPose {
  if (!isDesktop || !panelOpen) {
    switch (station) {
      case 'benchmarks':
        return { dist: 9.2, offsetX: 0, offsetY: -0.05, euler: [0.16, -1.25, 0] };
      case 'rc11':
        return { dist: 6.4, offsetX: 0.15, offsetY: -0.25, euler: [0.22, -0.32, 0] };
      case 'kernel':
        return { dist: 10.6, offsetX: 0, offsetY: -0.05, euler: [0.42, 0.65, 0] };
      case 'proofs':
        return { dist: 10.8, offsetX: 0, offsetY: -0.08, euler: [0.68, -0.82, 0] };
      default:
        return { dist: 9.4, offsetX: 0, offsetY: -0.05, euler: [0.34, -0.56, 0] };
    }
  }

  // Desktop asymmetric framing: Overview keeps left panel & 60% right 3D open;
  // Stations 2–5 dock Swiss Monograph sheet on the right & keep left 45% 3D open.
  switch (station) {
    case 'overview':
      return { dist: 9.2, offsetX: -1.15, offsetY: -0.04, euler: [0.34, -0.58, 0] };
    case 'benchmarks':
      return { dist: 9.8, offsetX: 1.55, offsetY: -0.05, euler: [0.15, -1.18, 0] };
    case 'rc11':
      return { dist: 6.9, offsetX: 1.35, offsetY: -0.32, euler: [0.20, -0.28, 0] };
    case 'kernel':
      return { dist: 11.4, offsetX: 1.75, offsetY: -0.05, euler: [0.40, 0.64, 0] };
    case 'proofs':
      return { dist: 11.2, offsetX: 1.75, offsetY: -0.10, euler: [0.66, -0.84, 0] };
  }
}

export async function mountCryoInstrument(options: CryoInstrumentOptions): Promise<CryoInstrumentHandle> {
  const { container, onReadout, onHoverPetal, onClickPetal, onContextLost } = options;
  const tier = detectQualityTier();
  const base = (import.meta.env.BASE_URL || '/').replace(/\/$/, '');

  if (tier === 'NO_WEBGL') {
    onReadout?.({
      tier: 'NO_WEBGL',
      modelLoaded: false,
      envSource: 'procedural',
      wasmReady: false,
      binaryBytes: 0,
      totalSwaps: 0,
      totalQ3Hops: 0,
      nsPerSwap: 22.7,
      rmwInstructions: 0,
      activePetals: 0,
    });
    return {
      setMode: () => {},
      setStation: () => {},
      setExploded: () => {},
      setPaused: () => {},
      resetView: () => {},
      triggerPulse: () => {},
      getTier: () => 'NO_WEBGL',
      dispose: () => {},
    };
  }

  const width = Math.max(container.clientWidth, 320);
  const height = Math.max(container.clientHeight, 240);

  const renderer = new THREE.WebGLRenderer({
    antialias: true,
    powerPreference: 'high-performance',
    alpha: false,
  });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, tier === 'ULTRA' ? 2 : 1.5));
  renderer.setSize(width, height, false);
  renderer.toneMapping = THREE.AgXToneMapping;
  renderer.toneMappingExposure = 1.14;
  renderer.outputColorSpace = THREE.SRGBColorSpace;
  renderer.domElement.style.width = '100%';
  renderer.domElement.style.height = '100%';
  renderer.domElement.style.display = 'block';
  renderer.domElement.style.touchAction = 'none';
  renderer.domElement.setAttribute('aria-hidden', 'true');
  container.appendChild(renderer.domElement);

  const scene = new THREE.Scene();
  scene.background = new THREE.Color('#0B0D12');
  scene.fog = new THREE.FogExp2('#0B0D12', 0.032);

  // Start immediately with procedural softbox PMREM, then upgrade seamlessly to Nano Banana studio HDR WebP
  let envRT = createProceduralStudioEnv(renderer);
  let envSource: 'hdr-webp' | 'procedural' = 'procedural';
  scene.environment = envRT.texture;

  const pmremLoader = new THREE.PMREMGenerator(renderer);
  pmremLoader.compileEquirectangularShader();
  const texLoader = new THREE.TextureLoader();
  let isDisposed = false;

  texLoader.load(
    `${base}/env/cryo-studio-env.webp`,
    (hdrTex) => {
      if (isDisposed) {
        hdrTex.dispose();
        return;
      }
      hdrTex.mapping = THREE.EquirectangularReflectionMapping;
      hdrTex.colorSpace = THREE.SRGBColorSpace;
      const nextRT = pmremLoader.fromEquirectangular(hdrTex);
      hdrTex.dispose();
      const prevRT = envRT;
      envRT = nextRT;
      scene.environment = envRT.texture;
      prevRT.dispose();
      envSource = 'hdr-webp';
    },
    undefined,
    () => {
      // Keep procedural studio PMREM seamlessly on error
    },
  );

  // Telephoto product optics (fov 26°)
  const camera = new THREE.PerspectiveCamera(26, width / height, 0.1, 80);
  const instrumentRoot = new THREE.Group();
  scene.add(instrumentRoot);

  // Initial station state
  let station: StationId = 'overview';
  let panelOpen = true;
  let isDesktop = window.matchMedia('(min-width: 1024px)').matches;
  const initialPose = getStationPose(station, panelOpen, isDesktop);
  let zoomDistance = initialPose.dist;
  let targetZoom = initialPose.dist;
  let camOffsetX = initialPose.offsetX;
  let targetOffsetX = initialPose.offsetX;
  let camOffsetY = initialPose.offsetY;
  let targetOffsetY = initialPose.offsetY;

  const initQuat = new THREE.Quaternion().setFromEuler(
    new THREE.Euler(initialPose.euler[0], initialPose.euler[1], initialPose.euler[2], 'YXZ'),
  );
  const targetQuat = initQuat.clone();
  instrumentRoot.quaternion.copy(initQuat);

  // Studio lights + cursor-reactive rim light
  const hemi = new THREE.HemisphereLight('#c8d6f8', '#0b0d12', 0.42);
  scene.add(hemi);
  const keyLight = new THREE.DirectionalLight('#f8f5ef', 2.4);
  keyLight.position.set(4.5, 6.2, 5.2);
  scene.add(keyLight);
  const cobaltFill = new THREE.DirectionalLight('#2558d6', 1.55);
  cobaltFill.position.set(-5.5, 1.8, 3.2);
  scene.add(cobaltFill);
  const cursorRim = new THREE.PointLight('#7FA3FF', 10.0, 16, 1.6);
  cursorRim.position.set(2.4, 2.2, 3.4);
  scene.add(cursorRim);
  const pointerTarget = new THREE.Vector2(0.25, 0.2);
  const pointerNDC = new THREE.Vector2(-10, -10);

  // Metrology Grid Stage Floor + Soft Radial Contact Shadow
  const gridHelper = new THREE.GridHelper(22, 44, '#1f2a44', '#141a26');
  gridHelper.position.y = -1.82;
  scene.add(gridHelper);

  const shadowTex = createContactShadowTexture();
  const shadowGeo = new THREE.PlaneGeometry(6.2, 6.2);
  const shadowMat = new THREE.MeshBasicMaterial({ map: shadowTex, transparent: true, depthWrite: false });
  const shadowMesh = new THREE.Mesh(shadowGeo, shadowMat);
  shadowMesh.rotation.x = -Math.PI / 2;
  shadowMesh.position.y = -1.80;
  scene.add(shadowMesh);

  // Concentric Proof Orbit Rings (lit softly on station === 'proofs')
  const proofRingGroup = new THREE.Group();
  proofRingGroup.position.y = -1.78;
  const proofRingMats: THREE.MeshBasicMaterial[] = [];
  for (const r of [2.15, 2.65, 3.15, 3.65]) {
    const rm = new THREE.MeshBasicMaterial({
      color: new THREE.Color(r === 2.15 ? '#7FA3FF' : '#5C6678'),
      transparent: true,
      opacity: 0.08,
      depthWrite: false,
    });
    proofRingMats.push(rm);
    const ring = new THREE.Mesh(new THREE.RingGeometry(r - 0.012, r + 0.012, 96), rm);
    ring.rotation.x = -Math.PI / 2;
    proofRingGroup.add(ring);
  }
  scene.add(proofRingGroup);

  // Procedural brushed titanium maps applied onto loaded CAD .glb materials
  const { roughnessMap, bumpMap } = createBrushedMetalMaps();
  const titaniumMat = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color('#202633'),
    metalness: 0.92,
    roughness: 0.9,
    roughnessMap,
    bumpMap,
    bumpScale: 0.009,
    anisotropy: 0.72,
    clearcoat: 0.34,
    clearcoatRoughness: 0.32,
  });

  const petalMatBase = new THREE.MeshPhysicalMaterial({
    color: new THREE.Color('#2a3345'),
    metalness: 0.9,
    roughness: 0.85,
    roughnessMap,
    bumpMap,
    bumpScale: 0.007,
    anisotropy: 0.65,
    clearcoat: 0.38,
  });

  const darkTrimMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color('#11151d'),
    metalness: 0.88,
    roughness: 0.42,
  });

  const bridgeMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color('#303b52'),
    metalness: 0.86,
    roughness: 0.35,
  });

  const glassMat = new THREE.ShaderMaterial({
    transparent: true,
    depthWrite: false,
    blending: THREE.AdditiveBlending,
    uniforms: {
      uColor: { value: new THREE.Color('#7FA3FF') },
      uAlertColor: { value: new THREE.Color('#F97066') },
      uAlertMix: { value: 0.0 },
    },
    vertexShader: `
      varying vec3 vNormal;
      varying vec3 vViewPos;
      void main() {
        vec4 mvPos = modelViewMatrix * vec4(position, 1.0);
        vViewPos = -mvPos.xyz;
        vNormal = normalize(normalMatrix * normal);
        gl_Position = projectionMatrix * mvPos;
      }
    `,
    fragmentShader: `
      uniform vec3 uColor;
      uniform vec3 uAlertColor;
      uniform float uAlertMix;
      varying vec3 vNormal;
      varying vec3 vViewPos;
      void main() {
        vec3 n = normalize(vNormal);
        vec3 v = normalize(vViewPos);
        float fresnel = pow(1.0 - max(dot(n, v), 0.0), 3.3);
        float alpha = clamp(fresnel * 0.46, 0.0, 0.62);
        vec3 col = mix(uColor, uAlertColor, uAlertMix);
        gl_FragColor = vec4(col * alpha, alpha);
      }
    `,
  });

  const colorIdle = new THREE.Color('#5C6678').multiplyScalar(0.85);
  const colorFeed = new THREE.Color('#7FA3FF').multiplyScalar(1.48);
  const colorGrain = new THREE.Color('#47CD89').multiplyScalar(1.58);
  const colorHarvest = new THREE.Color('#F2A65A').multiplyScalar(1.58);
  const colorCrit = new THREE.Color('#F97066').multiplyScalar(2.0);
  const colorHover = new THREE.Color('#FFFFFF').multiplyScalar(2.2);

  // References populated from loaded GLB CAD assembly
  let modelLoaded = false;
  let domeMesh: THREE.Mesh | null = null;
  let baseAccentMesh: THREE.Mesh | null = null;
  const poolGroups: Array<{ group: THREE.Group; basePos: THREE.Vector3; explodeDir: THREE.Vector3 }> = [];
  const petalEntries: Array<{
    index: number;
    poolId: number;
    localIdx: number;
    mesh: THREE.Mesh;
    ledMat: THREE.MeshBasicMaterial | null;
    basePos: THREE.Vector3;
    dirX: number;
  }> = [];
  const bridgeEntries: Array<{
    mesh: THREE.Mesh;
    curve: THREE.CatmullRomCurve3;
    fromPool: number;
    toPool: number;
  }> = [];
  const raycastTargets: THREE.Mesh[] = [];

  // 24 streaming signal pulses along Q3 XOR bridges
  const pulseGeo = new THREE.SphereGeometry(0.036, 10, 10);
  const pulseMat = new THREE.MeshBasicMaterial({ color: '#ffffff', toneMapped: false });
  const pulseInstanced = new THREE.InstancedMesh(pulseGeo, pulseMat, 24);
  pulseInstanced.instanceMatrix.setUsage(THREE.DynamicDrawUsage);
  for (let i = 0; i < 24; i++) {
    pulseInstanced.setColorAt(i, i % 2 === 0 ? colorFeed : colorGrain);
  }
  if (pulseInstanced.instanceColor) pulseInstanced.instanceColor.needsUpdate = true;
  instrumentRoot.add(pulseInstanced);

  // Compute canonical Q3 vertex positions for signal pulses (matches build-octulip-glb.mjs)
  const q3Positions: THREE.Vector3[] = [];
  for (let i = 0; i < 8; i++) {
    q3Positions.push(
      new THREE.Vector3((i & 1 ? 1 : -1) * 0.88, (i & 2 ? 1 : -1) * 0.72, (i & 4 ? 1 : -1) * 0.88),
    );
  }
  for (let i = 0; i < 8; i++) {
    for (let bit = 0; bit < 3; bit++) {
      const j = i ^ (1 << bit);
      if (j <= i) continue;
      const a = q3Positions[i];
      const b = q3Positions[j];
      const mid = new THREE.Vector3().addVectors(a, b).multiplyScalar(0.5);
      mid.add(mid.clone().normalize().multiplyScalar(0.20));
      bridgeEntries.push({
        mesh: new THREE.Mesh(),
        curve: new THREE.CatmullRomCurve3([a.clone(), mid, b.clone()]),
        fromPool: i,
        toPool: j,
      });
    }
  }

  // Load multi-part CAD octulip_core.glb
  const gltfLoader = new GLTFLoader();
  try {
    const gltf = await gltfLoader.loadAsync(`${base}/models/octulip_core.glb`);
    if (!isDisposed) {
      const cadRoot = gltf.scene;
      cadRoot.traverse((obj) => {
        if (obj.name.startsWith('Pool_') && obj instanceof THREE.Group) {
          const pId = Number(obj.name.split('_')[1]);
          const basePos = obj.position.clone();
          const explodeDir = basePos.clone().normalize();
          poolGroups[pId] = { group: obj, basePos, explodeDir };
        }
        if (obj instanceof THREE.Mesh) {
          if (obj.name === 'CryoDome') {
            obj.material = glassMat;
            domeMesh = obj;
          } else if (obj.name === 'BaseAccentRing') {
            obj.material = new THREE.MeshBasicMaterial({ color: colorFeed.clone(), toneMapped: false });
            baseAccentMesh = obj;
          } else if (obj.name.startsWith('PetalLed_')) {
            const lm = new THREE.MeshBasicMaterial({ color: colorIdle.clone(), toneMapped: false });
            obj.material = lm;
          } else if (obj.name.startsWith('Petal_')) {
            const idx = Number(obj.name.split('_')[1]);
            const poolId = Math.floor(idx / 3);
            const localIdx = idx % 3;
            obj.material = petalMatBase;
            obj.userData = { poolId, petalIndex: idx, localIdx };
            raycastTargets.push(obj);
            const ledChild = obj.children.find((c) => c.name.startsWith('PetalLed_')) as THREE.Mesh | undefined;
            petalEntries[idx] = {
              index: idx,
              poolId,
              localIdx,
              mesh: obj,
              ledMat: ledChild ? (ledChild.material as THREE.MeshBasicMaterial) : null,
              basePos: obj.position.clone(),
              dirX: q3Positions[poolId].x >= 0 ? 1 : -1,
            };
          } else if (obj.name.startsWith('Bridge_')) {
            obj.material = bridgeMat;
            const bIdx = Number(obj.name.split('_')[1]);
            if (bridgeEntries[bIdx]) bridgeEntries[bIdx].mesh = obj;
          } else if (
            obj.name.startsWith('KnurlFlute_') ||
            obj.name === 'CoreSpindle' ||
            obj.name === 'CrownCollar' ||
            obj.name.startsWith('PoolHub_')
          ) {
            obj.material = darkTrimMat;
          } else {
            obj.material = titaniumMat;
          }
        }
      });
      instrumentRoot.add(cadRoot);
      modelLoaded = true;
    }
  } catch {
    modelLoaded = false;
  }

  // Continuous EffectComposer (HalfFloatType + AgX + UnrealBloom threshold 1.05 + OutputPass)
  const composerTarget = new THREE.WebGLRenderTarget(width, height, {
    type: THREE.HalfFloatType,
    samples: tier === 'ULTRA' ? 4 : tier === 'HIGH' ? 2 : 0,
  });
  const composer = new EffectComposer(renderer, composerTarget);
  composer.addPass(new RenderPass(scene, camera));
  const bloomPass =
    tier === 'ECO'
      ? null
      : new UnrealBloomPass(new THREE.Vector2(width, height), 0.18, 0.35, 1.05);
  if (bloomPass) composer.addPass(bloomPass);
  composer.addPass(new OutputPass());

  try {
    await renderer.compileAsync(scene, camera);
  } catch {
    // Drivers without KHR_parallel_shader_compile fallback cleanly
  }

  // Live WASM engine
  const wasm = getOctulipWasm();
  void wasm.init();

  // Interactive runtime state
  let mode: InstrumentMode = 'single';
  let exploded = false;
  let explodeFactor = 0;
  let paused = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  let isVisible = true;
  let rafId = 0;
  let lastTime = performance.now();
  let simTime = 0;
  let lastWasmStep = 0;
  let lastReadoutPush = 0;
  let pulseEvent: 'none' | 'rc11-broken' | 'rc11-fixed' | 'wasm-burst' = 'none';
  let pulseEventEnergy = 0;
  let hoveredPetalIdx: number | null = null;
  let clickedPoolRipple: { poolId: number; energy: number } | null = null;

  const raycaster = new THREE.Raycaster();
  let dragging = false;
  let dragDistance = 0;
  const lastPointer = new THREE.Vector2();
  const qYaw = new THREE.Quaternion();
  const qPitch = new THREE.Quaternion();
  const axisY = new THREE.Vector3(0, 1, 0);
  const axisX = new THREE.Vector3(1, 0, 0);

  const onPointerDown = (e: PointerEvent) => {
    dragging = true;
    dragDistance = 0;
    lastPointer.set(e.clientX, e.clientY);
    renderer.domElement.setPointerCapture(e.pointerId);
  };

  const onPointerMove = (e: PointerEvent) => {
    const rect = renderer.domElement.getBoundingClientRect();
    if (rect.width > 0 && rect.height > 0) {
      pointerNDC.x = ((e.clientX - rect.left) / rect.width) * 2 - 1;
      pointerNDC.y = -(((e.clientY - rect.top) / rect.height) * 2 - 1);
      pointerTarget.copy(pointerNDC);
    }

    if (dragging) {
      const dx = e.clientX - lastPointer.x;
      const dy = e.clientY - lastPointer.y;
      dragDistance += Math.hypot(dx, dy);
      lastPointer.set(e.clientX, e.clientY);
      qYaw.setFromAxisAngle(axisY, dx * 0.0065);
      qPitch.setFromAxisAngle(axisX, dy * 0.0055);
      targetQuat.premultiply(qYaw);
      targetQuat.premultiply(qPitch);
      targetQuat.normalize();
      return;
    }

    // Raycast hover inspection on the 24 CAD petals
    if (raycastTargets.length > 0 && onHoverPetal) {
      raycaster.setFromCamera(pointerNDC, camera);
      const hits = raycaster.intersectObjects(raycastTargets, false);
      if (hits.length > 0) {
        const hitObj = hits[0].object as THREE.Mesh;
        const { poolId, petalIndex, localIdx } = hitObj.userData as {
          poolId: number;
          petalIndex: number;
          localIdx: number;
        };
        hoveredPetalIdx = petalIndex;
        renderer.domElement.style.cursor = 'pointer';
        const snap = wasm.getSnapshot();
        const st = snap.ready ? snap.petalStates[petalIndex] & 3 : localIdx % 4;
        onHoverPetal({
          poolId,
          petalIndex,
          localIdx,
          stateLabel: STATE_LABELS[st] ?? 'IDLE',
          screenX: e.clientX,
          screenY: e.clientY,
        });
      } else if (hoveredPetalIdx !== null) {
        hoveredPetalIdx = null;
        renderer.domElement.style.cursor = 'grab';
        onHoverPetal(null);
      }
    }
  };

  const onPointerUp = (e: PointerEvent) => {
    dragging = false;
    try {
      renderer.domElement.releasePointerCapture(e.pointerId);
    } catch {
      // ignore
    }
    // Click (minimal drag) fires real WASM swap + Q3 neighbor ripple
    if (dragDistance < 6 && raycastTargets.length > 0) {
      const rect = renderer.domElement.getBoundingClientRect();
      pointerNDC.x = ((e.clientX - rect.left) / rect.width) * 2 - 1;
      pointerNDC.y = -(((e.clientY - rect.top) / rect.height) * 2 - 1);
      raycaster.setFromCamera(pointerNDC, camera);
      const hits = raycaster.intersectObjects(raycastTargets, false);
      if (hits.length > 0) {
        const { poolId, petalIndex } = hits[0].object.userData as { poolId: number; petalIndex: number };
        if (wasm.isReady()) wasm.step(25_000, 35, true);
        clickedPoolRipple = { poolId, energy: 1.0 };
        onClickPetal?.(poolId, petalIndex);
        if (paused) renderSingleFrame(0);
      }
    }
  };

  const onPointerLeave = () => {
    hoveredPetalIdx = null;
    onHoverPetal?.(null);
  };

  const onWheel = (e: WheelEvent) => {
    if (!e.ctrlKey && !e.metaKey) return;
    e.preventDefault();
    targetZoom = THREE.MathUtils.clamp(targetZoom + e.deltaY * 0.005, 5.2, 14.5);
  };

  const onKeyDown = (e: KeyboardEvent) => {
    if (e.target instanceof HTMLInputElement || e.target instanceof HTMLTextAreaElement) return;
    let handled = false;
    if (e.key === 'ArrowLeft') {
      qYaw.setFromAxisAngle(axisY, -0.14);
      targetQuat.premultiply(qYaw);
      handled = true;
    } else if (e.key === 'ArrowRight') {
      qYaw.setFromAxisAngle(axisY, 0.14);
      targetQuat.premultiply(qYaw);
      handled = true;
    } else if (e.key === 'ArrowUp') {
      qPitch.setFromAxisAngle(axisX, -0.12);
      targetQuat.premultiply(qPitch);
      handled = true;
    } else if (e.key === 'ArrowDown') {
      qPitch.setFromAxisAngle(axisX, 0.12);
      targetQuat.premultiply(qPitch);
      handled = true;
    } else if (e.key === '+' || e.key === '=') {
      targetZoom = THREE.MathUtils.clamp(targetZoom - 0.55, 5.2, 14.5);
      handled = true;
    } else if (e.key === '-') {
      targetZoom = THREE.MathUtils.clamp(targetZoom + 0.55, 5.2, 14.5);
      handled = true;
    } else if (e.key === 'r' || e.key === 'R') {
      const p = getStationPose(station, panelOpen, isDesktop);
      targetQuat.setFromEuler(new THREE.Euler(p.euler[0], p.euler[1], p.euler[2], 'YXZ'));
      targetZoom = p.dist;
      handled = true;
    }
    if (handled) {
      e.preventDefault();
      if (paused) renderSingleFrame(0);
    }
  };

  const handleContextLost = (e: Event) => {
    e.preventDefault();
    cancelAnimationFrame(rafId);
    onContextLost?.();
  };

  renderer.domElement.addEventListener('pointerdown', onPointerDown);
  renderer.domElement.addEventListener('pointermove', onPointerMove);
  renderer.domElement.addEventListener('pointerup', onPointerUp);
  renderer.domElement.addEventListener('pointercancel', onPointerUp);
  renderer.domElement.addEventListener('pointerleave', onPointerLeave);
  renderer.domElement.addEventListener('wheel', onWheel, { passive: false });
  renderer.domElement.addEventListener('webglcontextlost', handleContextLost);
  window.addEventListener('keydown', onKeyDown);

  const onStageSignal = (e: Event) => {
    const detail = (e as CustomEvent<string>).detail;
    if (detail === 'rc11-broken' || detail === 'rc11-fixed' || detail === 'wasm-burst') {
      pulseEvent = detail;
      pulseEventEnergy = 1.0;
      if (detail === 'wasm-burst' && wasm.isReady()) wasm.burst(120_000);
      if (paused) renderSingleFrame(0);
    }
  };
  window.addEventListener('octulip:stage-signal', onStageSignal);

  const resizeObserver = new ResizeObserver((entries) => {
    if (isDisposed) return;
    const entry = entries[0];
    if (!entry) return;
    const w = Math.max(Math.round(entry.contentRect.width), 1);
    const h = Math.max(Math.round(entry.contentRect.height), 1);
    isDesktop = window.matchMedia('(min-width: 1024px)').matches;
    const p = getStationPose(station, panelOpen, isDesktop);
    targetOffsetX = p.offsetX;
    targetOffsetY = p.offsetY;
    camera.aspect = w / h;
    camera.updateProjectionMatrix();
    renderer.setSize(w, h, false);
    composer.setSize(w, h);
    if (bloomPass) bloomPass.resolution.set(w, h);
    if (paused) renderSingleFrame(0);
  });
  resizeObserver.observe(container);

  const intersectionObserver = new IntersectionObserver(
    (entries) => {
      isVisible = entries[0]?.isIntersecting ?? true;
    },
    { threshold: 0.02 },
  );
  intersectionObserver.observe(container);

  const onVisibilityChange = () => {
    lastTime = performance.now();
  };
  document.addEventListener('visibilitychange', onVisibilityChange);

  const tmpPos = new THREE.Vector3();
  const tmpQuat = new THREE.Quaternion();
  const tmpScale = new THREE.Vector3();
  const tmpMat = new THREE.Matrix4();

  const updateScene = (snap: OctulipWasmSnapshot, dt: number) => {
    const targetExplode = exploded || station === 'kernel' ? 1.0 : 0.0;
    explodeFactor = damp(explodeFactor, targetExplode, 5.8, dt);

    const isBroken = pulseEvent === 'rc11-broken' && pulseEventEnergy > 0.05;
    const isBurst = pulseEvent === 'wasm-burst' && pulseEventEnergy > 0.05;

    // Lift CryoDome upward during exploded CAD inspection
    if (domeMesh) {
      domeMesh.position.y = explodeFactor * 1.45;
      const domeScale = 1.0 + explodeFactor * 0.14;
      domeMesh.scale.setScalar(domeScale);
    }

    // Explode the 8 Q3 pool assemblies radially outward
    for (let p = 0; p < poolGroups.length; p++) {
      const pg = poolGroups[p];
      if (!pg) continue;
      const heat = snap.ready ? snap.poolHeat[p] : 0.25;
      const lift = explodeFactor * 0.62 + heat * 0.08;
      pg.group.position.copy(pg.basePos).addScaledVector(pg.explodeDir, lift);
    }

    // Drive individual 24 CAD petals + LED rails from live WASM memory
    const modeSpread = mode === 'multi' ? 0.22 : 0.17;
    for (let i = 0; i < petalEntries.length; i++) {
      const pe = petalEntries[i];
      if (!pe) continue;
      const st = snap.ready ? snap.petalStates[i] & 3 : (pe.poolId + pe.localIdx) % 4;
      const wave = Math.sin(simTime * (mode === 'multi' ? 2.6 : 1.5) + i * 0.45) * 0.015;
      const fanOut = explodeFactor * 0.28;
      pe.mesh.position.set(
        pe.basePos.x + pe.dirX * fanOut,
        (pe.localIdx - 1) * (modeSpread + explodeFactor * 0.08) + wave,
        pe.basePos.z,
      );

      if (pe.ledMat) {
        if (hoveredPetalIdx === i) {
          pe.ledMat.color.copy(colorHover);
        } else if (clickedPoolRipple && clickedPoolRipple.poolId === pe.poolId) {
          pe.ledMat.color.copy(colorHover);
        } else if (isBroken && i % 4 === 0) {
          pe.ledMat.color.copy(colorCrit);
        } else if (st === 1) {
          pe.ledMat.color.copy(colorFeed);
        } else if (st === 2) {
          pe.ledMat.color.copy(colorGrain);
        } else if (st === 3) {
          pe.ledMat.color.copy(colorHarvest);
        } else {
          pe.ledMat.color.copy(colorIdle);
        }
      }
    }

    if (baseAccentMesh) {
      const bm = baseAccentMesh.material as THREE.MeshBasicMaterial;
      bm.color.copy(isBroken ? colorCrit : mode === 'multi' ? colorHarvest : colorFeed);
    }

    // Proof concentric floor rings glow brighter on Station 5
    const targetRingOp = station === 'proofs' ? 0.42 : 0.08;
    proofRingMats.forEach((rm) => {
      rm.opacity = damp(rm.opacity, targetRingOp, 4.5, dt);
    });

    // Signal pulses along the 12 Q3 XOR bridges
    const speed = mode === 'multi' ? 0.48 : 0.32;
    const burstMul = isBurst ? 2.2 : 1.0;
    for (let i = 0; i < bridgeEntries.length; i++) {
      const be = bridgeEntries[i];
      const ripple =
        clickedPoolRipple &&
        (be.fromPool === clickedPoolRipple.poolId || be.toPool === clickedPoolRipple.poolId);
      for (let d = 0; d < 2; d++) {
        const pulseIdx = i * 2 + d;
        const u = ((simTime * speed * burstMul + i * 0.13 + d * 0.5) % 1 + 1) % 1;
        be.curve.getPointAt(u, tmpPos);
        const s = isBurst || ripple ? 1.55 : 1.0;
        tmpScale.set(s, s, s);
        tmpMat.compose(tmpPos, tmpQuat.identity(), tmpScale);
        pulseInstanced.setMatrixAt(pulseIdx, tmpMat);

        if (isBroken && i === 0) {
          pulseInstanced.setColorAt(pulseIdx, colorCrit);
        } else if (ripple) {
          pulseInstanced.setColorAt(pulseIdx, colorHover);
        } else if (mode === 'multi') {
          pulseInstanced.setColorAt(pulseIdx, d === 0 ? colorHarvest : colorFeed);
        } else {
          pulseInstanced.setColorAt(pulseIdx, d === 0 ? colorFeed : colorGrain);
        }
      }
    }
    pulseInstanced.instanceMatrix.needsUpdate = true;
    if (pulseInstanced.instanceColor) pulseInstanced.instanceColor.needsUpdate = true;

    glassMat.uniforms.uAlertMix.value = isBroken ? pulseEventEnergy : 0.0;
  };

  const renderSingleFrame = (dt: number) => {
    simTime += dt;
    if (pulseEventEnergy > 0) {
      pulseEventEnergy = Math.max(0, pulseEventEnergy - dt * 0.38);
      if (pulseEventEnergy === 0) pulseEvent = 'none';
    }
    if (clickedPoolRipple) {
      clickedPoolRipple.energy = Math.max(0, clickedPoolRipple.energy - dt * 0.9);
      if (clickedPoolRipple.energy === 0) clickedPoolRipple = null;
    }

    if (!dragging && !paused) {
      qYaw.setFromAxisAngle(axisY, dt * (station === 'rc11' ? 0.04 : 0.12));
      targetQuat.premultiply(qYaw);
    }

    instrumentRoot.quaternion.slerp(targetQuat, dragging ? 0.35 : 0.09);
    zoomDistance = damp(zoomDistance, targetZoom, 6.2, dt);
    camOffsetX = damp(camOffsetX, targetOffsetX, 6.2, dt);
    camOffsetY = damp(camOffsetY, targetOffsetY, 6.2, dt);

    camera.position.set(camOffsetX, 0.36 + camOffsetY, zoomDistance);
    camera.lookAt(camOffsetX, -0.06 + camOffsetY, 0);

    cursorRim.position.x = damp(cursorRim.position.x, pointerTarget.x * 4.2, 6.0, dt);
    cursorRim.position.y = damp(cursorRim.position.y, 1.5 + pointerTarget.y * 2.4, 6.0, dt);

    const now = performance.now();
    const stepIntervalMs = tier === 'ECO' ? 120 : 48;
    if (!paused && wasm.isReady() && now - lastWasmStep >= stepIntervalMs) {
      wasm.q3Enabled = mode === 'multi';
      wasm.step(tier === 'ECO' ? 1200 : 3200, mode === 'multi' ? 35 : 0, mode === 'multi');
      lastWasmStep = now;
    }

    const snap = wasm.getSnapshot();
    updateScene(snap, dt);
    composer.render();

    if (onReadout && now - lastReadoutPush >= 260) {
      lastReadoutPush = now;
      onReadout({
        tier,
        modelLoaded,
        envSource,
        wasmReady: snap.ready,
        binaryBytes: snap.binaryBytes,
        totalSwaps: snap.totalSwaps,
        totalQ3Hops: snap.totalQ3Hops,
        nsPerSwap: snap.nsPerSwap,
        rmwInstructions: mode === 'single' ? 0 : 7,
        activePetals: snap.activePetals || 24,
      });
    }
  };

  renderSingleFrame(0);

  const tick = (now: number) => {
    if (isDisposed) return;
    rafId = requestAnimationFrame(tick);
    const dt = Math.min((now - lastTime) / 1000, 0.05);
    lastTime = now;
    if (document.hidden || !isVisible) return;
    if (paused && !dragging && pulseEventEnergy <= 0 && !clickedPoolRipple) return;
    renderSingleFrame(dt);
  };
  rafId = requestAnimationFrame(tick);

  return {
    setMode: (next) => {
      mode = next;
      if (paused) renderSingleFrame(0);
    },
    setStation: (next, isOpen) => {
      station = next;
      panelOpen = isOpen;
      const p = getStationPose(station, panelOpen, isDesktop);
      targetZoom = p.dist;
      targetOffsetX = p.offsetX;
      targetOffsetY = p.offsetY;
      targetQuat.setFromEuler(new THREE.Euler(p.euler[0], p.euler[1], p.euler[2], 'YXZ'));
      if (paused) renderSingleFrame(0.016);
    },
    setExploded: (next) => {
      exploded = next;
      if (paused) renderSingleFrame(0.1);
    },
    setPaused: (next) => {
      paused = next;
      lastTime = performance.now();
    },
    resetView: () => {
      const p = getStationPose(station, panelOpen, isDesktop);
      targetQuat.setFromEuler(new THREE.Euler(p.euler[0], p.euler[1], p.euler[2], 'YXZ'));
      targetZoom = p.dist;
      targetOffsetX = p.offsetX;
      targetOffsetY = p.offsetY;
      if (paused) renderSingleFrame(0);
    },
    triggerPulse: (kind) => {
      pulseEvent = kind;
      pulseEventEnergy = 1.0;
      if (paused) renderSingleFrame(0);
    },
    getTier: () => tier,
    dispose: () => {
      isDisposed = true;
      cancelAnimationFrame(rafId);
      resizeObserver.disconnect();
      intersectionObserver.disconnect();
      document.removeEventListener('visibilitychange', onVisibilityChange);
      window.removeEventListener('octulip:stage-signal', onStageSignal);
      window.removeEventListener('keydown', onKeyDown);
      renderer.domElement.removeEventListener('pointerdown', onPointerDown);
      renderer.domElement.removeEventListener('pointermove', onPointerMove);
      renderer.domElement.removeEventListener('pointerup', onPointerUp);
      renderer.domElement.removeEventListener('pointercancel', onPointerUp);
      renderer.domElement.removeEventListener('pointerleave', onPointerLeave);
      renderer.domElement.removeEventListener('wheel', onWheel);
      renderer.domElement.removeEventListener('webglcontextlost', handleContextLost);

      scene.traverse((obj) => {
        if (obj instanceof THREE.Mesh || obj instanceof THREE.InstancedMesh) {
          obj.geometry.dispose();
          const mats = Array.isArray(obj.material) ? obj.material : [obj.material];
          mats.forEach((m) => m.dispose());
        }
      });
      roughnessMap.dispose();
      bumpMap.dispose();
      shadowTex.dispose();
      pmremLoader.dispose();
      envRT.dispose();
      composerTarget.dispose();
      composer.dispose();
      renderer.dispose();
      if (renderer.domElement.parentNode === container) {
        container.removeChild(renderer.domElement);
      }
    },
  };
}
