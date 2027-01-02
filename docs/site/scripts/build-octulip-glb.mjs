/**
 * Deterministic multi-part precision CAD `.glb` builder for Octulip Core v2.6.0.
 * Zero Blender/Colab/Hunyuan3D bloat — exports crisp beveled titanium CAD geometry
 * with exact named hierarchy directly to docs/site/public/models/octulip_core.glb.
 *
 * Hierarchy:
 *   ChassisGroup (plinth lathe, 48 knurl flutes, 8 cap bolts, crown collar, spindle)
 *   Pool_0 .. Pool_7 (8 Q3 hypercube hubs + mounting yokes)
 *   Petal_0 .. Petal_23 (24 beveled hexagonal-blade 16 KiB petals)
 *   PetalLed_0 .. PetalLed_23 (24 selective-emissive edge rails)
 *   Bridge_0 .. Bridge_11 (12 Q3 XOR hypercube conduits i ^ (1 << bit))
 *   CryoDome (high-res optical glass containment dome + flange)
 */
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import * as THREE from 'three';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const outPath = path.resolve(__dirname, '../public/models/octulip_core.glb');
fs.mkdirSync(path.dirname(outPath), { recursive: true });

// Minimal pure-Node glTF 2.0 binary (.glb) writer — zero DOM/FileReader dependencies
function buildGLB(root) {
  root.updateMatrixWorld(true);

  const chunks = []; // Buffer[]
  let byteOffset = 0;

  const bufferViews = [];
  const accessors = [];
  const materials = [];
  const matIndexMap = new Map();
  const meshes = [];
  const nodes = [];
  const nodeIndexMap = new Map();

  const pushBytes = (typedArray, target) => {
    const raw = Buffer.from(typedArray.buffer, typedArray.byteOffset, typedArray.byteLength);
    const pad = (4 - (raw.length % 4)) % 4;
    const viewIndex = bufferViews.length;
    bufferViews.push({
      buffer: 0,
      byteOffset,
      byteLength: raw.length,
      ...(target ? { target } : {}),
    });
    chunks.push(raw);
    if (pad > 0) chunks.push(Buffer.alloc(pad));
    byteOffset += raw.length + pad;
    return viewIndex;
  };

  const getOrAddMaterial = (mat) => {
    if (matIndexMap.has(mat.uuid)) return matIndexMap.get(mat.uuid);
    const idx = materials.length;
    const color = mat.color ? [mat.color.r, mat.color.g, mat.color.b, mat.opacity ?? 1] : [0.2, 0.2, 0.2, 1];
    const pbr = {
      baseColorFactor: color,
      metallicFactor: mat.metalness ?? 0.0,
      roughnessFactor: mat.roughness ?? 0.5,
    };
    const def = {
      name: mat.name || `mat_${idx}`,
      pbrMetallicRoughness: pbr,
    };
    if (mat.transparent) {
      def.alphaMode = 'BLEND';
    }
    if (mat.emissive && (mat.emissive.r + mat.emissive.g + mat.emissive.b) > 0.01) {
      def.emissiveFactor = [mat.emissive.r, mat.emissive.g, mat.emissive.b];
    }
    materials.push(def);
    matIndexMap.set(mat.uuid, idx);
    return idx;
  };

  const addAccessor = (geo, attrName, componentType, type, count, minMax = false) => {
    const attr = geo.getAttribute(attrName);
    if (!attr) return undefined;
    const arr = attr.array;
    const isPos = attrName === 'position';
    const bv = pushBytes(arr, isPos ? 34962 : 34962);
    const acc = {
      bufferView: bv,
      componentType,
      count,
      type,
    };
    if (minMax && isPos) {
      const min = [Infinity, Infinity, Infinity];
      const max = [-Infinity, -Infinity, -Infinity];
      for (let i = 0; i < count; i++) {
        const x = arr[i * 3], y = arr[i * 3 + 1], z = arr[i * 3 + 2];
        if (x < min[0]) min[0] = x;
        if (y < min[1]) min[1] = y;
        if (z < min[2]) min[2] = z;
        if (x > max[0]) max[0] = x;
        if (y > max[1]) max[1] = y;
        if (z > max[2]) max[2] = z;
      }
      acc.min = min;
      acc.max = max;
    }
    const idx = accessors.length;
    accessors.push(acc);
    return idx;
  };

  const addMesh = (mesh) => {
    const geo = mesh.geometry;
    if (!geo.getAttribute('normal')) geo.computeVertexNormals();
    const pos = geo.getAttribute('position');
    const posIdx = addAccessor(geo, 'position', 5126, 'VEC3', pos.count, true);
    const normIdx = addAccessor(geo, 'normal', 5126, 'VEC3', pos.count, false);
    const uvAttr = geo.getAttribute('uv');
    const uvIdx = uvAttr ? addAccessor(geo, 'uv', 5126, 'VEC2', uvAttr.count, false) : undefined;

    const prim = {
      attributes: {
        POSITION: posIdx,
        NORMAL: normIdx,
        ...(uvIdx !== undefined ? { TEXCOORD_0: uvIdx } : {}),
      },
      material: getOrAddMaterial(mesh.material),
    };

    const index = geo.getIndex();
    if (index) {
      const idxArr = index.count > 65535 || pos.count > 65535
        ? new Uint32Array(index.array)
        : new Uint16Array(index.array);
      const compType = idxArr instanceof Uint32Array ? 5125 : 5123;
      const bv = pushBytes(idxArr, 34963);
      const accIdx = accessors.length;
      accessors.push({ bufferView: bv, componentType: compType, count: idxArr.length, type: 'SCALAR' });
      prim.indices = accIdx;
    }

    const meshIdx = meshes.length;
    meshes.push({ name: mesh.name || `mesh_${meshIdx}`, primitives: [prim] });
    return meshIdx;
  };

  const visit = (obj) => {
    const nodeIdx = nodes.length;
    const node = {
      name: obj.name || `node_${nodeIdx}`,
    };
    const p = obj.position;
    if (p.x !== 0 || p.y !== 0 || p.z !== 0) node.translation = [p.x, p.y, p.z];
    const q = obj.quaternion;
    if (q.x !== 0 || q.y !== 0 || q.z !== 0 || q.w !== 1) node.rotation = [q.x, q.y, q.z, q.w];
    const s = obj.scale;
    if (s.x !== 1 || s.y !== 1 || s.z !== 1) node.scale = [s.x, s.y, s.z];

    if (obj.isMesh) {
      node.mesh = addMesh(obj);
    }
    nodes.push(node);
    nodeIndexMap.set(obj, nodeIdx);

    if (obj.children.length > 0) {
      node.children = obj.children.map((ch) => visit(ch));
    }
    return nodeIdx;
  };

  const rootNodeIdx = visit(root);
  const binBuffer = Buffer.concat(chunks);

  const gltfJson = {
    asset: { version: '2.0', generator: 'Octulip CAD GLB Builder' },
    scene: 0,
    scenes: [{ name: 'OctulipCoreScene', nodes: [rootNodeIdx] }],
    nodes,
    meshes,
    materials,
    accessors,
    bufferViews,
    buffers: [{ byteLength: binBuffer.length }],
  };

  let jsonBytes = Buffer.from(JSON.stringify(gltfJson), 'utf8');
  const jsonPad = (4 - (jsonBytes.length % 4)) % 4;
  if (jsonPad > 0) jsonBytes = Buffer.concat([jsonBytes, Buffer.alloc(jsonPad, 0x20)]);

  const totalLength = 12 + 8 + jsonBytes.length + 8 + binBuffer.length;
  const header = Buffer.alloc(12);
  header.writeUInt32LE(0x46546c67, 0); // "glTF"
  header.writeUInt32LE(2, 4);
  header.writeUInt32LE(totalLength, 8);

  const jsonHeader = Buffer.alloc(8);
  jsonHeader.writeUInt32LE(jsonBytes.length, 0);
  jsonHeader.writeUInt32LE(0x4e4f534a, 4); // "JSON"

  const binHeader = Buffer.alloc(8);
  binHeader.writeUInt32LE(binBuffer.length, 0);
  binHeader.writeUInt32LE(0x004e4942, 4); // "BIN\0"

  return Buffer.concat([header, jsonHeader, jsonBytes, binHeader, binBuffer]);
}

// ---------- Build Precision Multi-Part CAD Scene ----------
const root = new THREE.Group();
root.name = 'OctulipInstrument';

const matTitanium = new THREE.MeshStandardMaterial({
  name: 'AnodizedTitanium',
  color: new THREE.Color('#1d2330'),
  metalness: 0.92,
  roughness: 0.34,
});

const matDarkTrim = new THREE.MeshStandardMaterial({
  name: 'DarkMachinedTrim',
  color: new THREE.Color('#11151d'),
  metalness: 0.88,
  roughness: 0.42,
});

const matPetal = new THREE.MeshStandardMaterial({
  name: 'PetalBrushedTitanium',
  color: new THREE.Color('#283142'),
  metalness: 0.9,
  roughness: 0.32,
});

const matLed = new THREE.MeshStandardMaterial({
  name: 'PetalEdgeLed',
  color: new THREE.Color('#7FA3FF'),
  emissive: new THREE.Color('#7FA3FF'),
  metalness: 0.1,
  roughness: 0.25,
});

const matBridge = new THREE.MeshStandardMaterial({
  name: 'Q3ConduitBridge',
  color: new THREE.Color('#323d52'),
  metalness: 0.86,
  roughness: 0.36,
});

const matGlass = new THREE.MeshStandardMaterial({
  name: 'CryoOpticalGlass',
  color: new THREE.Color('#7FA3FF'),
  metalness: 0.1,
  roughness: 0.08,
  transparent: true,
  opacity: 0.22,
});

// 1. ChassisGroup
const chassis = new THREE.Group();
chassis.name = 'ChassisGroup';
root.add(chassis);

const plinthProfile = [
  new THREE.Vector2(0.0, -0.36),
  new THREE.Vector2(1.62, -0.36),
  new THREE.Vector2(1.74, -0.26),
  new THREE.Vector2(1.74, -0.10),
  new THREE.Vector2(1.56, 0.0),
  new THREE.Vector2(1.56, 0.08),
  new THREE.Vector2(1.30, 0.16),
  new THREE.Vector2(0.0, 0.16),
];
const plinth = new THREE.Mesh(new THREE.LatheGeometry(plinthProfile, 64), matTitanium);
plinth.name = 'ChassisPlinth';
plinth.position.y = -1.32;
chassis.add(plinth);

// 48 machined radial knurl flutes around the bezel
const fluteGeo = new THREE.BoxGeometry(0.025, 0.14, 0.045);
for (let i = 0; i < 48; i++) {
  const ang = (i / 48) * Math.PI * 2;
  const f = new THREE.Mesh(fluteGeo, matDarkTrim);
  f.name = `KnurlFlute_${i}`;
  f.position.set(Math.cos(ang) * 1.74, -1.50, Math.sin(ang) * 1.74);
  f.rotation.y = -ang + Math.PI / 2;
  chassis.add(f);
}

// 8 countersunk socket-head cap bolts at 45° intervals
const boltGeo = new THREE.CylinderGeometry(0.048, 0.048, 0.036, 6);
for (let i = 0; i < 8; i++) {
  const ang = (i / 8) * Math.PI * 2 + Math.PI / 8;
  const bolt = new THREE.Mesh(boltGeo, matTitanium);
  bolt.name = `CapBolt_${i}`;
  bolt.position.set(Math.cos(ang) * 1.44, -1.23, Math.sin(ang) * 1.44);
  chassis.add(bolt);
}

// Recessed cobalt accent ring
const accentRing = new THREE.Mesh(new THREE.TorusGeometry(1.62, 0.014, 12, 72), matLed);
accentRing.name = 'BaseAccentRing';
accentRing.rotation.x = Math.PI / 2;
accentRing.position.y = -1.27;
chassis.add(accentRing);

// Central stepped spindle + bearing collars
const spindle = new THREE.Mesh(new THREE.CylinderGeometry(0.16, 0.22, 2.58, 32), matDarkTrim);
spindle.name = 'CoreSpindle';
spindle.position.y = -0.02;
chassis.add(spindle);

for (const y of [-0.95, 0.0, 0.95]) {
  const bearing = new THREE.Mesh(new THREE.TorusGeometry(0.24, 0.022, 12, 36), matTitanium);
  bearing.name = `CoreBearing_${y}`;
  bearing.rotation.x = Math.PI / 2;
  bearing.position.y = y;
  chassis.add(bearing);
}

const crownCollar = new THREE.Mesh(new THREE.TorusGeometry(1.18, 0.024, 14, 64), matDarkTrim);
crownCollar.name = 'CrownCollar';
crownCollar.rotation.x = Math.PI / 2;
crownCollar.position.y = 1.24;
chassis.add(crownCollar);

// 2. Q3 Hypercube Pools (8) + 24 Beveled Hexagonal Petals
const poolPositions = [];
const half = 0.88;
for (let i = 0; i < 8; i++) {
  const sx = i & 1 ? 1 : -1;
  const sy = i & 2 ? 1 : -1;
  const sz = i & 4 ? 1 : -1;
  poolPositions.push(new THREE.Vector3(sx * half, sy * 0.72, sz * half));
}

const petalShape = new THREE.Shape();
petalShape.moveTo(-0.18, -0.095);
petalShape.lineTo(0.18, -0.095);
petalShape.lineTo(0.23, 0.0);
petalShape.lineTo(0.18, 0.095);
petalShape.lineTo(-0.18, 0.095);
petalShape.lineTo(-0.23, 0.0);
petalShape.closePath();

const petalGeo = new THREE.ExtrudeGeometry(petalShape, {
  depth: 0.036,
  bevelEnabled: true,
  bevelThickness: 0.009,
  bevelSize: 0.009,
  bevelSegments: 2,
  curveSegments: 4,
});
petalGeo.center();

const ledStripGeo = new THREE.BoxGeometry(0.36, 0.018, 0.016);
const hubGeo = new THREE.CylinderGeometry(0.125, 0.145, 0.36, 8);
const portCollarGeo = new THREE.CylinderGeometry(0.038, 0.038, 0.05, 12);

for (let p = 0; p < 8; p++) {
  const pos = poolPositions[p];
  const dirX = pos.x >= 0 ? 1 : -1;

  const poolGroup = new THREE.Group();
  poolGroup.name = `Pool_${p}`;
  poolGroup.position.copy(pos);
  root.add(poolGroup);

  const hub = new THREE.Mesh(hubGeo, matDarkTrim);
  hub.name = `PoolHub_${p}`;
  hub.rotation.y = Math.PI / 8;
  poolGroup.add(hub);

  const yoke = new THREE.Mesh(new THREE.BoxGeometry(0.26, 0.05, 0.12), matTitanium);
  yoke.name = `PoolYoke_${p}`;
  yoke.position.set(dirX * 0.16, 0, 0);
  poolGroup.add(yoke);

  for (let k = 0; k < 3; k++) {
    const idx = p * 3 + k;
    const petal = new THREE.Mesh(petalGeo, matPetal);
    petal.name = `Petal_${idx}`;
    petal.position.set(dirX * 0.32, (k - 1) * 0.17, 0);
    petal.rotation.y = dirX > 0 ? 0.12 : -0.12;
    poolGroup.add(petal);

    const led = new THREE.Mesh(ledStripGeo, matLed);
    led.name = `PetalLed_${idx}`;
    led.position.set(0, 0, 0.036);
    petal.add(led);
  }
}

// 3. 12 Q3 XOR Bridges (i ^ (1 << bit)) + machined end fittings
let bridgeIdx = 0;
for (let i = 0; i < 8; i++) {
  for (let bit = 0; bit < 3; bit++) {
    const j = i ^ (1 << bit);
    if (j <= i) continue;
    const a = poolPositions[i];
    const b = poolPositions[j];
    const mid = new THREE.Vector3().addVectors(a, b).multiplyScalar(0.5);
    mid.add(mid.clone().normalize().multiplyScalar(0.20));
    const curve = new THREE.CatmullRomCurve3([a.clone(), mid, b.clone()]);
    const bridgeMesh = new THREE.Mesh(new THREE.TubeGeometry(curve, 24, 0.017, 8, false), matBridge);
    bridgeMesh.name = `Bridge_${bridgeIdx}`;
    bridgeMesh.userData = { fromPool: i, toPool: j };
    root.add(bridgeMesh);

    const endA = new THREE.Mesh(portCollarGeo, matTitanium);
    endA.name = `BridgeFittingA_${bridgeIdx}`;
    endA.position.copy(a.clone().lerp(mid, 0.12));
    root.add(endA);

    bridgeIdx++;
  }
}

// 4. Optical Cryo-Glass Containment Dome
const domeGeo = new THREE.SphereGeometry(1.82, 48, 32);
const dome = new THREE.Mesh(domeGeo, matGlass);
dome.name = 'CryoDome';
root.add(dome);

const glb = buildGLB(root);
fs.writeFileSync(outPath, glb);
console.log(`[build-octulip-glb] wrote ${outPath} (${(glb.length / 1024).toFixed(1)} KiB)`);
